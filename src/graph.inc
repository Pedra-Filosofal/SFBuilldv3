/* Degree and CSR are immutable. Each execution copies only live degrees. */
typedef struct {
    const char *path;
    SF_Publication kind;
    size_t owner;
} sfz_Product;
typedef struct {
    sfz_Map producer;  /* name -> product slot, not task index */
    sfz_Map *declared; /* larger explicit input sets for argv and depfile membership */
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
    /* Products whose previous installation was interrupted before a commit.
       Only these paths may exist without an accepted history record. */
    const sfz_Map *claims;
} SF_Context;
typedef struct {
    SF_Paths names;
    sfz_Map index;
} sfz_Claims;
static void sfz_claims_free(sfz_Claims *claims) {
    free(claims->index.v);
    sf_paths_free(&claims->names);
    claims->index = (sfz_Map){0};
}
/* Atomic ownership journal written before product installation. A crash can
   install products before the first history commit; without this record the
   next session cannot distinguish them from unrelated pre-existing files. */
static bool sfz_claims_load(const char *state, sfz_Claims *claims) {
    char *path = sf_path_join(state, "inflight.sf3");
    sf_priv_Stat st;
    SF_Result k = sfz_product(path, &st);
    if (k == SF_PENDING) {
        free(path);
        return true;
    }
    FILE *f = k == SF_REUSED ? sf_priv_read_stream(path, &st) : NULL;
    free(path);
    if (!f)
        return false;
    if (st.st_size < 8 + 4 + 5 + 32 || (uint64_t)st.st_size > SFZ_CHECKPOINT_LIMIT) {
        fclose(f);
        return false;
    }
    sfz_Wire w;
    char magic[8];
    uint32_t n = 0;
    bool ok = sfz_wire_begin(&w, f, (size_t)st.st_size) && sfz_take(&w, magic, 8) &&
              !memcmp(magic, "SF3I\001\0\0\0", 8) && sfz_get32(&w, &n) && n && n <= SFZ_MAX &&
              n <= (w.n - w.at) / 5;
    for (size_t i = 0; ok && i < n; i++) {
        char *s = sfz_getpath(&w);
        if (!s || !sfz_path(s) || (i && strcmp(claims->names.v[i - 1], s) >= 0)) {
            free(s);
            ok = false;
            break;
        }
        SFZ_PUSH(&claims->names, s);
    }
    ok = sfz_wire_done(&w, ok && claims->names.n == n && w.at == w.n);
    for (size_t i = 0; ok && i < claims->names.n; i++)
        ok = sfz_insert(&claims->index, claims->names.v[i], i);
    if (!ok)
        sfz_claims_free(claims);
    return ok;
}
static bool sfz_claims_write(const char *state, const char **names, size_t n) {
    char *path = sf_path_join(state, "inflight.sf3");
    if (!n) {
        bool ok = sfz_remove(path);
        free(path);
        return ok;
    }
    const char **sorted = sf_priv_zero(n, sizeof *sorted);
    if (n)
        memcpy(sorted, names, n * sizeof *names);
    qsort(sorted, n, sizeof *sorted, sfz_cmp);
    size_t count = 0;
    for (size_t i = 0; i < n; i++)
        if (!count || strcmp(sorted[count - 1], sorted[i]))
            sorted[count++] = sorted[i];
    char *tmp = NULL;
    FILE *f = sfz_stage(path, &tmp);
    bool ok = false;
    if (f) {
        sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
        sfz_write(&w, "SF3I\001\0\0\0", 8);
        sfz_write32(&w, count);
        for (size_t i = 0; i < count; i++)
            sfz_writepath(&w, sorted[i]);
        ok = sfz_publish(f, tmp, path, sfz_writer_done(&w));
    }
    free(sorted);
    free(path);
    return ok;
}
/* New claims are added to any uncommitted claims from an earlier crash. */
static bool sfz_claims_save(const char *state, const sfz_Graph *g) {
    sfz_Claims previous = {0};
    if (!sfz_claims_load(state, &previous))
        return false;
    const char **names = sf_priv_zero(previous.names.n + g->products, sizeof *names);
    size_t n = 0;
    for (size_t i = 0; i < previous.names.n; i++)
        names[n++] = previous.names.v[i];
    for (size_t i = 0; i < g->products; i++)
        if (g->wanted[g->out[i].owner])
            names[n++] = g->out[i].path;
    bool ok = sfz_claims_write(state, names, n);
    free(names);
    sfz_claims_free(&previous);
    return ok;
}
/* Restore the claims that existed before this session, discarding only the
   paths this session added after a clean rollback. */
static void sfz_claims_restore(const char *state, const sfz_Claims *claims) {
    const char **names = sf_priv_zero(claims->names.n, sizeof *names);
    for (size_t i = 0; i < claims->names.n; i++)
        names[i] = claims->names.v[i];
    (void)sfz_claims_write(state, names, claims->names.n);
    free(names);
}
/* A successful session accepted every wanted product and keeps unrelated
   uncommitted claims from an earlier crash. No history is re-read here. */
static void sfz_claims_finish(const char *state, const sfz_Claims *previous,
                              const sfz_History *history, const sfz_Graph *g) {
    sfz_Map wanted = {0};
    for (size_t i = 0; i < g->products; i++)
        if (g->wanted[g->out[i].owner])
            sfz_insert(&wanted, g->out[i].path, 0);
    const char **keep = sf_priv_zero(previous->names.n, sizeof *keep);
    size_t n = 0;
    for (size_t i = 0; i < previous->names.n; i++) {
        const char *name = previous->names.v[i];
        if (!sfz_previous(history, name) && sfz_lookup(&wanted, name) == SIZE_MAX)
            keep[n++] = name;
    }
    (void)sfz_claims_write(state, keep, n);
    free(keep);
    free(wanted.v);
}
static void sfz_claims_clear(const char *state) {
    char *path = sf_path_join(state, "inflight.sf3");
    sfz_remove(path);
    free(path);
}
/* A clean may proceed only for products already owned by accepted history. */
static bool sfz_claims_cleanable(const sfz_Claims *claims, const sfz_History *history) {
    for (size_t i = 0; i < claims->names.n; i++)
        if (!sfz_previous(history, claims->names.v[i]))
            return false;
    return true;
}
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
/* Shared by declaration and profile rebasing. Only entire arguments count. */
static size_t sfz_arg_product(const sfz_Graph *g, size_t task, const SF_Task *t, size_t j,
                              const size_t **literal) {
    const char *arg = t->argv[j];
    if (j && (sfz_prefix(t, arg) || sfz_out_index(arg) != SIZE_MAX || !strcmp(arg, "{dep}")))
        return SIZE_MAX;
    if (*literal && **literal == j) {
        (*literal)++;
        return SIZE_MAX;
    }
    size_t slot = sfz_lookup(&g->producer, arg);
    return slot != SIZE_MAX && g->out[slot].owner != task ? slot : SIZE_MAX;
}
static bool sfz_placeholders(const SF_Task *t, size_t count, bool *seen, const SF_Request *r,
                             size_t i, const char *path) {
    size_t dep = 0;
    for (size_t j = 1; t->argv[j]; j++) {
        const char *token = t->argv[j] + sfz_prefix(t, t->argv[j]);
        size_t slot = sfz_out_index(token);
        if (slot != SIZE_MAX) {
            if (slot == SFZ_MAX)
                return sfz_declaration(
                    r, i, path,
                    "argv[%zu] expected {out} or {out:N} with a decimal index, got %.96s", j,
                    token);
            if (slot >= count)
                return sfz_declaration(r, i, path,
                                       "argv[%zu] expected output index 0..%zu, got %zu", j,
                                       count - 1, slot);
            if (seen[slot])
                return sfz_declaration(
                    r, i, path,
                    "argv[%zu] duplicate output placeholder for slot %zu, expected exactly one", j,
                    slot);
            seen[slot] = true;
        } else if (!strcmp(token, "{dep}"))
            dep++;
    }
    for (size_t slot = 0; slot < count; slot++)
        if (!seen[slot])
            return sfz_declaration(r, i, path,
                                   "missing output placeholder, expected one {out:%zu}%s, got 0",
                                   slot, slot ? "" : " or {out}");
    unsigned expected = t->policy.discovery != SF_DEP_NONE;
    if (dep != expected)
        return sfz_declaration(r, i, path, "discovery %s, expected %u {dep} placeholders, got %zu",
                               expected ? "enabled" : "disabled", expected, dep);
    return true;
}
static bool sfz_recipe(const SF_Task *t, size_t count, const SF_Request *r, size_t i,
                       const char *path) {
    if (!t->argv || !sfz_nonempty(t->argv[0]))
        return sfz_declaration(r, i, path, "argv[0] expected a nonempty executable, got %s",
                               t->argv ? sfz_value_text(t->argv[0]) : "NULL argv");
    if ((unsigned)t->policy.discovery > SF_DEP_MSVC)
        return sfz_declaration(r, i, path,
                               "discovery expected SF_DEP_NONE, SF_DEP_GNU or SF_DEP_MSVC, got %u",
                               (unsigned)t->policy.discovery);
    if ((unsigned)t->policy.toolchain.driver > SF_DRIVER_CLANG_CL)
        return sfz_declaration(r, i, path,
                               "toolchain.driver expected GNU, MSVC or clang-cl, got %u",
                               (unsigned)t->policy.toolchain.driver);
    if (t->policy.discovery == SF_DEP_MSVC && (!t->inputs || !t->inputs[0]))
        return sfz_declaration(r, i, path,
                               "SF_DEP_MSVC expected a source at inputs[0], got no inputs");
    size_t projections = t->projections ? sfz_len(t->inputs) : 0;
    if (t->projection_count != projections)
        return sfz_declaration(
            r, i, path, "projection_count expected %zu (%s), got %zu", projections,
            t->projections ? "one per input" : "projections is NULL", t->projection_count);
    for (size_t j = 0; j < t->projection_count; j++)
        if ((unsigned)t->projections[j] > SF_EXISTS)
            return sfz_declaration(
                r, i, path,
                "projections[%zu] expected SF_DEFAULT, SF_CONTENT, SF_STAMP or SF_EXISTS, got %u",
                j, (unsigned)t->projections[j]);
    const SF_Exec *x = &t->policy.execution;
    if (x->host && t->argv[0][0] == '-')
        return sfz_declaration(
            r, i, path,
            "remote argv[0] expected an executable, got a leading '-' (use ./ for a local path)");
    if (x->host && !sfz_host(x->host))
        return sfz_declaration(
            r, i, path, "execution.host expected a valid SSH host without a leading '-', got %.96s",
            sfz_value_text(x->host));
    if (x->host && !sfz_nonempty(x->identity))
        return sfz_declaration(
            r, i, path, "execution.identity expected a nonempty remote environment ID, got %s",
            sfz_value_text(x->identity));
    if (x->ssh && !x->host)
        return sfz_declaration(r, i, path, "execution.ssh expected execution.host, got NULL");
    if (x->ssh && !*x->ssh)
        return sfz_declaration(r, i, path,
                               "execution.ssh expected an executable, got an empty string");
    bool one = false, *seen = count == 1 ? &one : sf_priv_zero(count, sizeof *seen);
    bool ok = sfz_placeholders(t, count, seen, r, i, path);
    if (seen != &one)
        free(seen);
    return ok;
}
/* After Kahn's pass every remaining node has a remaining predecessor.
   Follow one per node to discard any tail. The builder sorts consumers
   first, so reverse its witness to always print "depends on" arrows. */
typedef struct {
    const char *name;
    size_t prev, next;
} sfz_CycleNode;
static bool sfz_cycle(const SF_Request *r, const char *prefix, sfz_CycleNode *nodes, size_t n,
                      size_t start, bool reverse) {
    for (size_t k = 0; k < n; k++)
        start = nodes[start].prev;
    size_t first = start, i = start;
    do {
        if (i < first)
            first = i;
        size_t prev = nodes[i].prev;
        nodes[prev].next = i;
        i = prev;
    } while (i != start);
    sfz_Message message = {0};
    sfz_message_append(&message, prefix);
    i = first;
    do {
        sfz_message_append(&message, nodes[i].name);
        sfz_message_append(&message, " -> ");
        i = reverse ? nodes[i].next : nodes[i].prev;
    } while (i != first);
    sfz_message_append(&message, nodes[first].name);
    sfz_error(r, SF_DIAG_ORDER, SIZE_MAX, NULL, message.text);
    free(message.text);
    return false;
}
static bool sfz_declare(const SF_Config *c, const SF_Request *r, sfz_Graph *g) {
    size_t n = c->count;
    if (!n || n > SFZ_MAX)
        return sfz_declaration(r, SIZE_MAX, NULL, "count expected 1..%u tasks, got %zu", SFZ_MAX,
                               n);
    if (!c->tasks)
        return sfz_declaration(r, SIZE_MAX, NULL, "tasks expected %zu entries, got NULL", n);
    g->task_count = n;
    g->degree = sf_priv_zero(n, sizeof(size_t));
    g->offset = sf_priv_zero(n + 1, sizeof(size_t));
    g->order = sf_priv_zero(n, sizeof(size_t));
    g->wanted = sf_priv_zero(n, sizeof(bool));
    g->first = sf_priv_zero(n + 1, sizeof *g->first);
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        if (t->output && (t->outputs || t->output_count))
            return sfz_declaration(r, i, t->output,
                                   "output cannot be combined with outputs or output_count");
        if (!t->output && !t->outputs)
            return sfz_declaration(r, i, NULL,
                                   "expected output or a typed outputs array, got neither");
        if (!t->output && !t->output_count)
            return sfz_declaration(r, i, NULL, "outputs expected a positive output_count, got 0");
        if (!t->output && t->policy.publication != SF_FILE)
            return sfz_declaration(r, i, NULL,
                                   "typed outputs expected policy.publication = SF_FILE, got %u "
                                   "(set each output kind instead)",
                                   (unsigned)t->policy.publication);
        size_t count = t->output ? 1 : t->output_count;
        if (count > SFZ_MAX - g->products)
            return sfz_error(r, SF_DIAG_DECLARATION, i, NULL, "too many products");
        g->products += count;
        g->first[i + 1] = g->products;
    }
    g->out = sf_priv_zero(g->products, sizeof *g->out);
    sfz_map_hint(&g->producer, g->products);
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        size_t base = g->first[i];
        for (size_t u = base; u < g->first[i + 1]; u++) {
            SF_Output o =
                t->output ? (SF_Output){t->output, t->policy.publication} : t->outputs[u - base];
            if ((unsigned)o.kind > SF_TREE)
                return sfz_declaration(r, i, o.path,
                                       "output %zu expected SF_FILE, SF_PROGRAM or SF_TREE, got %u",
                                       u - base, (unsigned)o.kind);
            if (!sfz_path(o.path))
                return sfz_declaration(r, i, o.path,
                                       "output %zu expected a canonical relative path, got %.120s",
                                       u - base, sfz_value_text(o.path));
            if (!sfz_safe_product(c, o.path))
                return sfz_declaration(r, i, o.path, "output overlaps %s",
                                       sfz_overlap(c->state, o.path) ? "the state directory"
                                                                     : "a search root");
            if (!sfz_insert(&g->producer, o.path, u))
                return sfz_declaration(r, i, o.path,
                                       "duplicate output, already declared by task %zu",
                                       sfz_owner(g, o.path));
            g->out[u] = (sfz_Product){o.path, o.kind, i};
        }
        if (!sfz_recipe(t, g->first[i + 1] - base, r, i, g->out[base].path))
            return false;
    }
    for (size_t u = 0; u < g->products; u++)
        if (sfz_ancestor(&g->producer, g->out[u].path))
            return sfz_error(r, SF_DIAG_DECLARATION, g->out[u].owner, g->out[u].path,
                             "nested products");
    size_t ne = 0;
    for (size_t i = 0; i < n; i++) {
        const SF_Task *t = c->tasks + i;
        bool index = sfz_len(t->inputs) > SFZ_INDEX_THRESHOLD;
        if (index && !g->declared)
            g->declared = sf_priv_zero(n, sizeof *g->declared);
        for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
            const char *p = t->inputs[j];
            if (!sfz_path(p))
                return sfz_declaration(r, i, p,
                                       "inputs[%zu] expected a canonical relative path, got %.120s",
                                       j, sfz_value_text(p));
            if (sfz_overlap(c->state, p))
                return sfz_declaration(r, i, p, "inputs[%zu] overlaps state directory %.120s", j,
                                       c->state);
            if (sfz_ancestor(&g->producer, p))
                return sfz_declaration(
                    r, i, p, "inputs[%zu] is inside a product, declare the product itself", j);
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
        const size_t *literal = t->literal_args;
        const char *path = g->out[g->first[i]].path;
        for (size_t j = 0; t->argv[j]; j++) {
            size_t slot = sfz_arg_product(g, i, t, j, &literal);
            if (slot != SIZE_MAX &&
                !sfz_declared(&(SF_Context){.cfg = c, .graph = g}, i, t->argv[j]))
                return sfz_declaration(
                    r, i, path,
                    "argv[%zu] references product '%.120s' of task %zu. Add it to inputs "
                    "or mark a literal with .literal_args = SF_LITERAL_ARGS(%zu)",
                    j, t->argv[j], g->out[slot].owner, j);
        }
        if (literal && *literal != SIZE_MAX)
            return sfz_declaration(
                r, i, path,
                "invalid literal_args index %zu. Use increasing argv indices and skip placeholders",
                *literal);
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
    if (tail != n && r->observer.emit) {
        sfz_CycleNode *nodes = sf_priv_zero(n, sizeof *nodes);
        size_t start = SIZE_MAX;
        for (size_t i = 0; i < n; i++) {
            if (!work[i])
                continue;
            if (start == SIZE_MAX)
                start = i;
            nodes[i].name = g->out[g->first[i]].path;
            for (size_t k = g->offset[i]; k < g->offset[i + 1]; k++)
                nodes[g->edges[k]].prev = i;
        }
        sfz_cycle(r, "dependency cycle: ", nodes, n, start, false);
        free(nodes);
    }
    free(work);
    if (tail != n)
        return false;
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
