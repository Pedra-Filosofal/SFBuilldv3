/* Diagnostic fingerprints are auxiliary. Aggregate action/product evidence
   remains the only authority for planning, acceptance and certificates. */
const char *sf_coordinate(SF_Coordinate c) {
    static const char *const labels[] = {"none",      "context",  "environment", "declaration",
                                         "toolchain", "tool",     "executor",    "argv",
                                         "search",    "input",    "discovery",   "output",
                                         "scope",     "producer", "action"};
    return (unsigned)c < sizeof labels / sizeof *labels ? labels[c] : "invalid";
}
static void sfz_parts(const SF_Context *c, const SF_ObsEpoch *e, size_t i, sfz_Detail *d) {
    const SF_Task *t = c->cfg->tasks + i;
    const sfz_Graph *g = c->graph;
    const SF_Toolchain *tools = &t->policy.toolchain;
    d->part[SF_COORD_CONTEXT - 1] = e->base_context;
    d->part[SF_COORD_ENVIRONMENT - 1] = e->context;
    d->part[SF_COORD_TOOL - 1] = sfz_value_at(&e->tools, t->argv[0])->value;
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_num(&h, t->policy.discovery);
    sfz_num(&h, t->policy.always_run);
    sfz_num(&h, g->first[i + 1] - g->first[i]);
    for (size_t u = g->first[i]; u < g->first[i + 1]; u++) {
        sfz_text(&h, g->out[u].path);
        sfz_num(&h, g->out[u].kind);
    }
    for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
        sfz_text(&h, t->inputs[j]);
        sfz_num(&h, sfz_projection(t, j));
        sfz_num(&h, sfz_owner(g, t->inputs[j]) != SIZE_MAX);
    }
    d->part[SF_COORD_DECLARATION - 1] = sfz_end(&h);
    h = sf_priv_hash_init();
    sfz_num(&h, tools->driver);
    sfz_text(&h, tools->identity ? tools->identity : "");
    d->part[SF_COORD_TOOLCHAIN - 1] = sfz_end(&h);
    h = sf_priv_hash_init();
    sfz_executor_key(&h, c, e, t);
    d->part[SF_COORD_EXECUTOR - 1] = sfz_end(&h);
    h = sf_priv_hash_init();
    sfz_argv_key(&h, t);
    d->part[SF_COORD_ARGV - 1] = sfz_end(&h);
    if (t->policy.discovery != SF_DEP_NONE)
        d->part[SF_COORD_SEARCH - 1] = e->names;
}
/* Corresponds to the local projection in sfz_action. An absent required
   input has no current digest. Discovered duplicates of declared inputs
   are ignored, including when the explicit edge uses a weaker projection. */
static bool sfz_input_digest(const SF_Context *c, const SF_ObsEpoch *e, const sfz_Value *overlay,
                             const char *path, SF_Projection proj, SF_Digest *out) {
    size_t from = sfz_lookup(&c->graph->producer, path);
    const sfz_Value *v =
        from == SIZE_MAX ? sfz_value_at(&e->files, path) : (overlay ? overlay : e->products) + from;
    if (!v || (!v->present && (from != SIZE_MAX || proj != SF_EXISTS)))
        return false;
    if (proj == SF_EXISTS) {
        *out = (SF_Digest){0};
        out->bytes[0] = v->present;
    } else if (proj == SF_STAMP)
        *out = v->stamp;
    else if (v->hashed)
        *out = proj == SF_CONTENT ? v->content : v->value;
    else
        return false;
    return true;
}
/* Capture the execution site only for newly produced/imported actions.
   Reuse and local repair retain the original production site. */
static void sfz_origin(SF_Execution *x, size_t base, SF_Origin kind, const char *worker) {
    sfz_Detail *d = sfz_alloc(&x->names.storage, sizeof *d, _Alignof(sfz_Detail));
    *d = (sfz_Detail){.origin = kind, .worker = worker};
    x->rows[base].detail = d;
}
static void sfz_capture_detail(const SF_Context *c, const SF_ObsEpoch *after, SF_Execution *x,
                               size_t i, size_t *budget) {
    size_t base = c->graph->first[i];
    sfz_Record *r = x->rows + base;
    if (!r->detail || !x->undo[base].installed || x->undo[base].repaired)
        return;
    sfz_Detail *d = r->detail;
    sfz_parts(c, after, i, d);
    const SF_Task *t = c->cfg->tasks + i;
    size_t n = sfz_len(t->inputs);
    if (n > *budget || r->count > *budget - n)
        return;
    d->n = n + r->count;
    *budget -= d->n;
    d->values = sfz_alloc(&x->names.storage, d->n * sizeof(SF_Digest), _Alignof(SF_Digest));
    for (size_t j = 0; j < d->n; j++) {
        const char *path = j < n ? t->inputs[j] : r->deps[j - n];
        if (j >= n && sfz_declared(c, i, path)) {
            d->values[j] = (SF_Digest){0};
            continue;
        }
        if (!sfz_input_digest(c, after, NULL, path, j < n ? sfz_projection(t, j) : SF_DEFAULT,
                              d->values + j)) {
            d->n = 0;
            break;
        }
    }
}
static void sfz_difference(SF_Explanation *d, SF_Coordinate k, const char *path,
                           const SF_Digest *old, const SF_Digest *now) {
    d->coordinate = k;
    d->path = path;
    d->has_old = old != NULL;
    d->has_new = now != NULL;
    if (old)
        d->old_digest = *old;
    if (now)
        d->new_digest = *now;
}
static void sfz_explain_action(const SF_Context *c, const SF_ObsEpoch *e, const SF_Execution *x,
                               const sfz_Detail *current, SF_Explanation *d) {
    size_t i = d->task;
    const SF_Task *t = c->cfg->tasks + i;
    const sfz_Graph *g = c->graph;
    const sfz_Record *row = x->rows + g->first[i];
    const sfz_Record *old = sfz_previous(c->history, row->path);
    const sfz_Detail *prev = old ? old->detail : NULL;
    if (d->reason == SF_MATCH) {
        /* A producer ran or was repaired but this consumer's projected
           action remained equal. Report the edge where propagation stopped. */
        for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
            size_t u = sfz_lookup(&g->producer, t->inputs[j]);
            if (u == SIZE_MAX || !x->undo[u].installed)
                continue;
            d->producer = g->out[u].owner;
            d->coordinate = SF_COORD_PRODUCER;
            d->projection = sfz_projection(t, j);
            d->path = t->inputs[j];
            break;
        }
        return;
    }
    if (d->reason == SF_FORCED || d->reason == SF_COLD || d->reason == SF_PROVISIONAL)
        return;
    for (size_t u = g->first[i]; u < g->first[i + 1]; u++) {
        const sfz_Record *r = x->rows + u, *prior = sfz_previous(c->history, r->path);
        if (!prior)
            continue;
        if (d->reason != SF_BLOCKED && !sfz_scope_matches(prior, e->scope)) {
            sfz_difference(d, SF_COORD_SCOPE, r->path, &prior->scope, &e->scope);
            return;
        }
        if (d->reason == SF_MISSING || d->reason == SF_PRODUCT_CHANGED) {
            if (!r->evidence.present || !sfz_equal(prior->evidence.product, r->evidence.product)) {
                sfz_difference(d, SF_COORD_OUTPUT, r->path, &prior->evidence.product,
                               r->evidence.present ? &r->evidence.product : NULL);
                return;
            }
        }
    }
    if (prev && d->reason == SF_ACTION_CHANGED && row->evidence.complete) {
        for (unsigned j = 0; j < SF_COORD_SEARCH; j++)
            if (!sfz_equal(prev->part[j], current->part[j])) {
                SF_Coordinate k = (SF_Coordinate)(j + 1);
                sfz_difference(d, k, k == SF_COORD_TOOL ? t->argv[0] : row->path, prev->part + j,
                               current->part + j);
                return;
            }
    }
    size_t n = sfz_len(t->inputs);
    bool known =
        prev && prev->n == n + row->count &&
        sfz_equal(prev->part[SF_COORD_DECLARATION - 1], current->part[SF_COORD_DECLARATION - 1]);
    for (size_t j = 0; j < n + row->count; j++) {
        const char *path = j < n ? t->inputs[j] : row->deps[j - n];
        if (j >= n && sfz_declared(c, i, path))
            continue;
        size_t producer = sfz_owner(g, path);
        SF_Projection proj = j < n ? sfz_projection(t, j) : SF_DEFAULT;
        SF_Digest value;
        bool present = sfz_input_digest(c, e, x->values, path, proj, &value);
        if (d->reason == SF_BLOCKED && (producer == SIZE_MAX || present))
            continue;
        if (present && (!known || sfz_equal(value, prev->values[j])))
            continue;
        d->projection = proj;
        d->producer = producer;
        sfz_difference(d,
                       d->reason == SF_BLOCKED ? SF_COORD_PRODUCER
                       : j < n                 ? SF_COORD_INPUT
                                               : SF_COORD_DISCOVERY,
                       path, known ? prev->values + j : NULL, present ? &value : NULL);
        return;
    }
    sfz_difference(d, SF_COORD_ACTION, row->path, old ? &old->evidence.action : NULL,
                   row->evidence.complete ? &row->evidence.action : NULL);
}
static SF_Truth sfz_truth(bool value) {
    return value ? SF_TRUE : SF_FALSE;
}
static bool sfz_describe(const SF_Context *c, const SF_ObsEpoch *e, SF_Execution *x, size_t i,
                         SF_FpDiag why) {
    const SF_Request *r = c->request;
    const sfz_Graph *g = c->graph;
    const size_t base = g->first[i];
    const sfz_Record *row = x->rows + base, *old = sfz_previous(c->history, row->path);
    sfz_Detail now = {0};
    sfz_parts(c, e, i, &now);
    SF_Explanation *d = x->causes + i;
    *d = (SF_Explanation){.task = i, .producer = SIZE_MAX, .path = row->path, .reason = why.reason};
    sfz_explain_action(c, e, x, &now, d);
    const SF_Explanation *cause = d->producer == SIZE_MAX ? NULL : x->causes + d->producer;
    if (cause && cause->reason != SF_MATCH) {
        d->root_task = cause->root_task;
        d->root_coordinate = cause->root_coordinate;
        d->root_path = cause->root_path;
    } else {
        d->root_task = i;
        d->root_coordinate = d->coordinate;
        d->root_path = d->path;
    }
    if (r->explain && r->observer.emit) {
        SF_Event event = {.kind = SF_EV_EXPLAIN,
                          .task = i,
                          .path = row->path,
                          .message = sf_reason(why.reason),
                          .code = why.result,
                          .explanation = d};
        r->observer.emit(r->observer.user, &event);
    }
    if (!r->provenance)
        return true;
    const sfz_Detail *detail = old ? old->detail : NULL;
    bool current =
        old && row->evidence.complete && sfz_equal(old->evidence.action, row->evidence.action) &&
        sfz_scope_matches(old, e->scope) && why.reason != SF_FORCED && why.reason != SF_PROVISIONAL;
    for (size_t u = base; u < g->first[i + 1]; u++) {
        const sfz_Record *product = x->rows + u, *prior = sfz_previous(c->history, product->path);
        const SF_Evidence *v = &product->evidence;
        bool same_task = prior && old && sfz_equal(prior->evidence.action, old->evidence.action);
        SF_Provenance p = {
            .task = i,
            .slot = u - base,
            .declaration = c->cfg->tasks + i,
            .path = product->path,
            .kind = product->kind,
            .historical = prior ? &prior->evidence : NULL,
            .observed = v,
            .discovered = same_task ? old->deps : NULL,
            .discovered_count = same_task ? old->count : 0,
            .action_equal = prior && v->complete
                                ? sfz_truth(sfz_equal(prior->evidence.action, v->action))
                                : SF_UNKNOWN,
            .result_equal =
                prior && why.reason != SF_BLOCKED
                    ? sfz_truth(v->present && sfz_equal(prior->evidence.product, v->product))
                    : SF_UNKNOWN,
            .predicted_current = why.result == SF_REUSED,
            .incidences_current = same_task && current,
            .provisional = prior && prior->provisional,
            .origin = same_task && detail ? detail->origin : SF_ORIGIN_UNKNOWN,
            .worker = same_task && detail ? detail->worker : NULL,
            .explanation = d,
            .argv_digest = now.part[SF_COORD_ARGV - 1],
            .tool_digest = now.part[SF_COORD_TOOL - 1]};
        if (!r->provenance(r->provenance_user, &p))
            return sfz_error(r, SF_DIAG_OPERATION, i, p.path, "provenance visitor aborted");
    }
    return true;
}
