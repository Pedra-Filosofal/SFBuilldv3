/* Degree and CSR are immutable. Each execution copies only live degrees. */
typedef struct {
    const char *path;
    SF_Publication kind;
    size_t owner;
} sfz_Product;
typedef struct {
    sfz_Map producer;  /* name -> product slot, not task index */
    sfz_Map *declared; /* larger explicit input sets for depfile membership */
    size_t task_count;
    sfz_Product *out;
    size_t *first, products, wanted_products;
    size_t *degree, *offset, *edges, *order;
    bool *wanted;
    size_t count;
} sfz_Graph;
typedef struct {
    const SF_Config *cfg;
    const sfz_Graph *graph;
    const sfz_History *history;
    const SF_Request *request;
    const char *guard, *cache, *workspace;
    bool certifying;
} SF_Context;
static void sfz_graph_free(sfz_Graph *g) {
    free(g->producer.v);
    if (g->declared) {
        for (size_t i = 0; i < g->task_count; i++)
            free(g->declared[i].v);
        free(g->declared);
    }
    free(g->out);
    free(g->first);
    free(g->degree);
    free(g->offset);
    free(g->edges);
    free(g->order);
    free(g->wanted);
}
static bool sfz_safe_product(const SF_Config *c, const char *path) {
    if (!sfz_path(path) || sfz_overlap(c->state, path))
        return false;
    for (size_t i = 0; c->roots && c->roots[i]; i++)
        if (sfz_overlap(c->roots[i], path))
            return false;
    return true;
}
static size_t sfz_owner(const sfz_Graph *g, const char *path) {
    size_t p = sfz_lookup(&g->producer, path);
    return p == SIZE_MAX ? SIZE_MAX : g->out[p].owner;
}
static bool sfz_declared(const SF_Context *ctx, size_t i, const char *path) {
    const sfz_Map *index = ctx->graph->declared;
    if (index && index[i].cap)
        return sfz_lookup(index + i, path) != SIZE_MAX;
    const char *const *inputs = ctx->cfg->tasks[i].inputs;
    for (size_t j = 0; inputs && inputs[j]; j++)
        if (!strcmp(inputs[j], path))
            return true;
    return false;
}
/* An old discovery may no longer be valid after a graph edit. Invalidate
   the action and let the new command supply a fresh dependency list. */
static bool sfz_external_dependency(const SF_Context *ctx, const char *path) {
    const sfz_Map *current = &ctx->graph->producer;
    const sfz_Map *old = &ctx->history->index;
    return !sfz_overlap(ctx->cfg->state, path) && sfz_lookup(current, path) == SIZE_MAX &&
           sfz_lookup(old, path) == SIZE_MAX && !sfz_ancestor(current, path) &&
           (!old->n || !sfz_ancestor(old, path));
}
static SF_Projection sfz_projection(const SF_Task *t, size_t j) {
    return t->projections ? t->projections[j] : SF_DEFAULT;
}
/* SIZE_MAX denotes a literal. An invalid reserved token is out of range. */
static size_t sfz_out_index(const char *arg) {
    if (!strcmp(arg, "{out}"))
        return 0;
    if (strncmp(arg, "{out:", 5))
        return SIZE_MAX;
    const char *p = arg + 5;
    if (*p < '0' || *p > '9' || (*p == '0' && p[1] != '}'))
        return SFZ_MAX;
    size_t n = 0;
    do {
        n = n * 10 + (size_t)(*p++ - '0');
        if (n >= SFZ_MAX)
            return SFZ_MAX;
    } while (*p >= '0' && *p <= '9');
    return strcmp(p, "}") ? SFZ_MAX : n;
}
/* Only the exact native driver forms are special. Literal arguments are
   never searched or interpolated. Keep validation and expansion in sync. */
static size_t sfz_prefix(const SF_Task *t, const char *arg) {
    if (t->policy.toolchain.driver == SF_DRIVER_GNU)
        return 0;
    if (!strcmp(arg, "/Fo{out}"))
        return 3;
    if (!strcmp(arg, "/OUT:{out}"))
        return 5;
    return !strcmp(arg, "/clang:{dep}") ? 7 : 0;
}
static bool sfz_recipe(const SF_Task *t, size_t count) {
    if (!t->argv || !sfz_nonempty(t->argv[0]) || (unsigned)t->policy.discovery > SF_DEP_MSVC ||
        (unsigned)t->policy.toolchain.driver > SF_DRIVER_CLANG_CL ||
        (t->policy.discovery == SF_DEP_MSVC && (!t->inputs || !t->inputs[0])) ||
        (t->projections ? t->projection_count != sfz_len(t->inputs) : t->projection_count != 0))
        return false;
    for (size_t j = 0; j < t->projection_count; j++)
        if ((unsigned)t->projections[j] > SF_EXISTS)
            return false;
    const SF_Exec *x = &t->policy.execution;
    if (x->host && (t->argv[0][0] == '-' || !sfz_nonempty(x->host) || !sfz_nonempty(x->identity)))
        return false;
    if (x->ssh && (!x->host || !*x->ssh))
        return false;
    size_t out = 0, dep = 0;
    bool one = false, *seen = count == 1 ? &one : sf_priv_zero(count, sizeof *seen);
    bool ok = true;
    for (size_t j = 1; t->argv[j]; j++) {
        const char *token = t->argv[j] + sfz_prefix(t, t->argv[j]);
        size_t slot = sfz_out_index(token);
        if (slot != SIZE_MAX) {
            if (slot >= count || seen[slot]) {
                ok = false;
                break;
            }
            seen[slot] = true;
            out++;
        }
        dep += !strcmp(token, "{dep}");
    }
    if (seen != &one)
        free(seen);
    return ok && out == count && dep == (t->policy.discovery != SF_DEP_NONE);
}
static bool sfz_declare(const SF_Config *c, const SF_Request *r, sfz_Graph *g) {
    size_t n = c->count;
    if (!n || n > SFZ_MAX || !c->tasks)
        return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, NULL, "empty or oversized graph");
    g->task_count = n;
    g->degree = sf_priv_zero(n, sizeof(size_t));
    g->offset = sf_priv_zero(n + 1, sizeof(size_t));
    g->order = sf_priv_zero(n, sizeof(size_t));
    g->wanted = sf_priv_zero(n, sizeof(bool));
    g->first = sf_priv_zero(n + 1, sizeof *g->first);
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        if (t->output ? (t->outputs || t->output_count)
                      : (!t->outputs || !t->output_count || t->policy.publication != SF_FILE))
            return sfz_error(r, SF_DIAG_DECLARATION, i, t->output,
                             "declare either output or typed outputs");
        size_t count = t->output ? 1 : t->output_count;
        if (count > SFZ_MAX - g->products)
            return sfz_error(r, SF_DIAG_DECLARATION, i, NULL, "too many products");
        g->products += count;
        g->first[i + 1] = g->products;
    }
    g->out = sf_priv_zero(g->products, sizeof *g->out);
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        size_t base = g->first[i];
        for (size_t u = base; u < g->first[i + 1]; u++) {
            SF_Output o =
                t->output ? (SF_Output){t->output, t->policy.publication} : t->outputs[u - base];
            if ((unsigned)o.kind > SF_TREE || !sfz_safe_product(c, o.path) ||
                !sfz_insert(&g->producer, o.path, u))
                return sfz_error(r, SF_DIAG_DECLARATION, i, o.path, "invalid or duplicate output");
            g->out[u] = (sfz_Product){o.path, o.kind, i};
        }
        if (!sfz_recipe(t, g->first[i + 1] - base))
            return sfz_error(r, SF_DIAG_DECLARATION, i, g->out[base].path,
                             "invalid recipe, projections or placeholders");
    }
    for (size_t u = 0; u < g->products; u++)
        if (sfz_ancestor(&g->producer, g->out[u].path))
            return sfz_error(r, SF_DIAG_DECLARATION, g->out[u].owner, g->out[u].path,
                             "nested products");
    size_t ne = 0;
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        bool index = t->policy.discovery != SF_DEP_NONE && sfz_len(t->inputs) > 8;
        if (index && !g->declared)
            g->declared = sf_priv_zero(n, sizeof *g->declared);
        for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
            const char *p = t->inputs[j];
            if (!sfz_path(p) || sfz_overlap(c->state, p) || sfz_ancestor(&g->producer, p))
                return sfz_error(r, SF_DIAG_DECLARATION, i, p,
                                 "invalid input or descendant of a product");
            if (index)
                sfz_insert(g->declared + i, p, j);
            size_t from = sfz_owner(g, p);
            if (from != SIZE_MAX) {
                if (ne == SIZE_MAX / sizeof(size_t))
                    return sfz_error(r, SF_DIAG_DECLARATION, i, p, "too many dependencies");
                g->degree[i]++;
                g->offset[from + 1]++;
                ne++;
            }
        }
    }
    for (size_t i = 1; i <= n; i++)
        g->offset[i] += g->offset[i - 1];
    g->edges = sf_priv_zero(ne, sizeof(size_t));
    size_t *work = sf_priv_zero(n, sizeof *work);
    memcpy(work, g->offset, n * sizeof *work);
    for (size_t i = 0; i < n; i++) {
        const char *const *inputs = c->tasks[i].inputs;
        for (size_t j = 0; inputs && inputs[j]; j++) {
            size_t from = sfz_owner(g, inputs[j]);
            if (from != SIZE_MAX)
                g->edges[work[from]++] = i;
        }
    }
    memcpy(work, g->degree, n * sizeof *work);
    size_t tail = 0;
    for (size_t i = 0; i < n; i++)
        if (!work[i])
            g->order[tail++] = i;
    for (size_t at = 0; at < tail; at++) {
        size_t i = g->order[at];
        for (size_t k = g->offset[i]; k < g->offset[i + 1]; k++)
            if (!--work[g->edges[k]])
                g->order[tail++] = g->edges[k];
    }
    free(work);
    if (tail != n)
        return sfz_error(r, SF_DIAG_ORDER, SIZE_MAX, NULL, "dependency cycle");
    bool all = !r->targets || !r->targets[0];
    for (size_t j = 0; r->targets && r->targets[j]; j++) {
        size_t i = sfz_owner(g, r->targets[j]);
        if (i == SIZE_MAX)
            return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, r->targets[j], "unknown target");
        g->wanted[i] = true;
    }
    for (size_t k = n; k; k--) {
        size_t i = g->order[k - 1];
        g->wanted[i] |= all;
        if (!g->wanted[i])
            continue;
        g->count++;
        g->wanted_products += g->first[i + 1] - g->first[i];
        const char *const *inputs = c->tasks[i].inputs;
        for (size_t j = 0; inputs && inputs[j]; j++) {
            size_t from = sfz_owner(g, inputs[j]);
            if (from != SIZE_MAX)
                g->wanted[from] = true;
        }
    }
    return true;
}
/* Reusing the name of a retired output as an input or moving it under a
   current source root requires an explicit clean of the old declaration. */
static bool sfz_ownership(const SF_Context *ctx) {
    const SF_Config *c = ctx->cfg;
    const sfz_History *h = ctx->history;
    const sfz_Map *m = &ctx->graph->producer;
    for (size_t i = 0; i < h->count; i++) {
        const sfz_Record *r = h->rows + i;
        size_t k = sfz_lookup(m, r->path);
        if (!sfz_safe_product(c, r->path) || sfz_ancestor(m, r->path) ||
            (k != SIZE_MAX && ctx->graph->out[k].kind != r->kind))
            return sfz_error(ctx->request, SF_DIAG_OWNERSHIP, SIZE_MAX, r->path,
                             "prior ownership conflict");
    }
    for (size_t i = 0; i < c->count; i++) {
        const SF_Task *t = c->tasks + i;
        for (size_t u = ctx->graph->first[i]; u < ctx->graph->first[i + 1]; u++) {
            const char *name = ctx->graph->out[u].path;
            if (sfz_ancestor(&h->index, name))
                return sfz_error(ctx->request, SF_DIAG_OWNERSHIP, i, name,
                                 "inside earlier product");
        }
        for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
            const char *s = t->inputs[j];
            if (sfz_ancestor(&h->index, s) || (sfz_lookup(m, s) == SIZE_MAX && sfz_previous(h, s)))
                return sfz_error(ctx->request, SF_DIAG_OWNERSHIP, i, s,
                                 "input conflicts with prior output");
        }
    }
    return true;
}
