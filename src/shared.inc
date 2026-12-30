/* Shared hits are candidates until the normal E1 acceptance completes. A
   dependency hint only supplies names. It never supplies observed values. */
static bool sfz_portable_task(const SF_Context *ctx, const SF_ObsEpoch *e, size_t i) {
    const SF_Task *t = ctx->cfg->tasks + i;
    if (t->policy.always_run || t->policy.execution.host ||
        !sfz_value_at(&e->tools, t->argv[0])->hashed)
        return false;
    for (size_t j = 0; j < t->projection_count; j++)
        if (t->projections[j] == SF_STAMP)
            return false;
    return true;
}
static bool sfz_portable_deps(const SF_Context *ctx, size_t i, const sfz_Record *row) {
    if ((row->count != 0) != (ctx->cfg->tasks[i].policy.discovery != SF_DEP_NONE))
        return false;
    for (size_t j = 0; j < row->count; j++) {
        const char *p = row->deps[j];
        if (sfz_declared(ctx, i, p))
            continue;
        if (!sfz_path(p) && (!sfz_absolute(p) || sfz_overlap(p, ctx->workspace) ||
                             sfz_overlap(p, ctx->request->shared.directory)))
            return false;
        if (!sfz_external_dependency(ctx, p))
            return false;
    }
    return true;
}
static bool sfz_shared_key(const SF_Context *ctx, size_t i, const SF_ObsEpoch *e,
                           const SF_Execution *x, sfz_Record row, SF_Digest *out) {
    if (!sfz_action(ctx, i, e, x ? x->values : NULL, x ? &x->extra : NULL, &row, SFZ_SHARED) ||
        !row.evidence.complete)
        return false;
    *out = row.evidence.action;
    return true;
}
/* A direct key covers declared inputs and names under the search roots.
   Re-read the hinted files in this workspace to derive the full action. */
static bool sfz_find_action(const SF_Context *ctx, size_t i, const SF_ObsEpoch *e, SF_Execution *x,
                            SF_Paths *hint, sfz_Record *row, sfz_Receipt *receipt) {
    if (!sfz_shared_key(ctx, i, e, x, (sfz_Record){0}, &receipt->probe))
        return false;
    if (ctx->cfg->tasks[i].policy.discovery == SF_DEP_NONE) {
        receipt->action = receipt->probe;
        return true;
    }
    if (!sfz_hint_load(ctx, i, receipt->probe, hint))
        return false;
    row->deps = (const char *const *)hint->v;
    row->count = hint->n;
    if (!sfz_portable_deps(ctx, i, row))
        return false;
    for (size_t j = 0; j < hint->n; j++) {
        const char *p = hint->v[j];
        if (sfz_declared(ctx, i, p))
            continue;
        const sfz_Value *v = sfz_value_at(&e->files, p);
        if (v && v->hashed)
            continue;
        /* The extra table borrows its keys past the lifetime of this hint. */
        if (!sfz_read_input(&x->extra, sfz_intern(&x->names, p), false, true))
            return false;
    }
    return sfz_shared_key(ctx, i, e, x, *row, &receipt->action);
}
static bool sfz_fetch_group(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x,
                            sfz_Job *job, const sfz_Artifact *items, sfz_Record *candidate) {
    const sfz_Graph *g = ctx->graph;
    size_t i = job->task, base = g->first[i];
    if (!sfz_action(ctx, i, e, x->values, &x->extra, candidate, SFZ_LOCAL) ||
        !candidate->evidence.complete)
        return false;
    for (size_t u = base; u < g->first[i + 1]; u++) {
        const sfz_Product *o = g->out + u;
        const sfz_Artifact *a = items + (u - base);
        const sfz_Record *prior = sfz_previous(ctx->history, o->path);
        if (prior && !prior->provisional && sfz_scope_matches(prior, e->scope) &&
            sfz_equal(prior->evidence.action, candidate->evidence.action) &&
            !sfz_equal(prior->evidence.product, a->product)) {
            sfz_emit(ctx->request, SF_EV_WARNING, i, o->path,
                     "shared result disagrees with accepted local history", 0);
            return false;
        }
        if (e->products[u].present && sfz_equal(e->products[u].value, a->product))
            continue;
        char **stage = job->stages + (u - base);
        *stage = sfz_stage_product(o);
        if (!*stage || !(o->kind == SF_TREE ? sfz_fetch_tree(ctx, i, o->path, a, *stage)
                                            : sfz_fetch_blob(ctx, a, *stage))) {
            sfz_emit(ctx->request, SF_EV_WARNING, i, o->path, "missing or invalid shared object",
                     0);
            return false;
        }
    }
    return true;
}
/* SF_PENDING is a safe cache miss. Once installation starts, an error must
   stop the build and use the regular undo path, never launch a second job. */
static SF_Result sfz_shared_restore(const SF_Context *ctx, size_t i, const SF_ObsEpoch *e,
                                    SF_Execution *x) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i], n = g->first[i + 1] - base;
    sfz_Receipt *receipt = x->receipts + i;
    SF_Paths hint = {0};
    sfz_Record candidate = {0};
    SF_Result result = SF_PENDING;
    if (sfz_find_action(ctx, i, e, x, &hint, &candidate, receipt)) {
        sfz_Artifact *items = sf_priv_zero(n, sizeof *items);
        if (sfz_uncontested(ctx, i, receipt->action) &&
            sfz_manifest_load(ctx, i, receipt->action, items)) {
            sfz_Job job = {.task = i, .stages = sf_priv_zero(n, sizeof(char *))};
            if (sfz_fetch_group(ctx, e, x, &job, items, &candidate)) {
                SF_Paths *d = x->discovered + i;
                for (size_t j = 0; j < hint.n; j++)
                    SFZ_PUSH(d, sfz_intern(&x->names, hint.v[j]));
                sfz_Record *first = x->rows + base;
                first->deps = (const char *const *)d->v;
                first->count = d->n;
                result = SF_ERROR;
                if (sfz_resolve(ctx, e, x, i) && first->evidence.complete &&
                    sfz_finish(ctx, e, x, &job, false)) {
                    bool match = true;
                    for (size_t j = 0; j < n; j++)
                        if (!sfz_equal(first[j].evidence.product, items[j].product))
                            match = false;
                    if (match) {
                        receipt->hit = true;
                        result = SF_EXECUTED;
                    }
                }
            }
            sfz_release_job(g, &job);
        }
        free(items);
    }
    sf_paths_free(&hint);
    return result;
}
/* Cache publication is delayed until local commit. Prepare the identity from
   independent E1 values and compare it to any imported action. */
static bool sfz_shared_accept(const SF_Context *ctx, size_t i, const SF_ObsEpoch *e,
                              const SF_Execution *x) {
    sfz_Receipt *r = x->receipts + i;
    if (!r->hit && (!r->executed || ctx->request->shared.read_only))
        return true;
    const sfz_Record *row = x->rows + ctx->graph->first[i];
    SF_Digest probe, key;
    if (!sfz_portable_task(ctx, e, i) || !sfz_portable_deps(ctx, i, row) ||
        !sfz_shared_key(ctx, i, e, NULL, (sfz_Record){0}, &probe) ||
        !sfz_shared_key(ctx, i, e, NULL, *row, &key))
        return !r->hit;
    if (r->hit)
        return sfz_equal(r->action, key) && sfz_equal(r->probe, probe);
    r->action = key;
    r->probe = probe;
    r->ready = true;
    return true;
}
static bool sfz_shared_store(const SF_Context *ctx, size_t i, const SF_Execution *x) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i], n = g->first[i + 1] - base;
    const sfz_Receipt *r = x->receipts + i;
    const sfz_Record *first = x->rows + base;
    sfz_Artifact *items = sf_priv_zero(n, sizeof *items);
    bool ok = true;
    for (size_t j = 0; ok && j < n; j++) {
        const sfz_Record *row = first + j;
        const sfz_Value *v = x->values + base + j;
        sf_priv_Stat st;
        sfz_Artifact *a = items + j;
        a->product = row->evidence.product;
        a->content = v->content;
        if (row->kind == SF_TREE) {
            ok = sfz_store_tree(ctx, i, row->path, a, x->undo[base + j].inventory);
            continue;
        }
        if (sfz_product(row->path, &st) != SF_REUSED) {
            ok = false;
            break;
        }
        sf_priv_Hash h = sf_priv_hash_init();
        a->mode = sfz_permissions(&st);
        sfz_mode(&h, &st);
        sfz_digest(&h, a->content);
        ok = sfz_equal(sfz_end(&h), a->product) && sfz_store_blob(ctx, row->path, a->content);
    }
    /* Make the manifest visible only after every CAS object is available.
       Concurrent writers use unique staging paths and atomic replacement. */
    if (ok)
        ok = sfz_publish_manifest(ctx, i, r->action, items);
    if (ok && first->count)
        ok = sfz_publish_hint(ctx, i, r->probe, first);
    free(items);
    return ok;
}
static void sfz_shared_publish(const SF_Context *ctx, const SF_Execution *x, SF_Report *report) {
    for (size_t i = 0; i < ctx->cfg->count; i++)
        if (x->receipts[i].ready) {
            if (sfz_shared_store(ctx, i, x))
                report->shared_stores++;
            else
                sfz_emit(ctx->request, SF_EV_WARNING, i, ctx->graph->out[ctx->graph->first[i]].path,
                         "shared cache publication failed", 0);
        }
}
