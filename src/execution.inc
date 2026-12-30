/* Only execution mutates scheduler state. E0 and history remain sealed.
   On success rows[i] is the consumer-visible evidence for product i. */
typedef struct {
    sfz_Record *rows;
    sfz_Value *values;
    SF_Digest *comparison;
    sfz_Receipt *receipts;
    SF_Paths *discovered;
    sfz_Dictionary names;
    sfz_Values extra;
    sfz_Undo *undo;
    size_t *queue, *degree;
    size_t tail, done, active;
    sfz_Job *jobs;
    SF_Arena scratch; /* only the scheduler's synchronous spawn path */
    SF_Explanation *causes;
    size_t *busy, next_worker;
    bool changed, history_dirty;
} SF_Execution;
static void sfz_execution_init(SF_Execution *x, const SF_Context *ctx, size_t jobs) {
    size_t n = ctx->cfg->count, products = ctx->graph->products;
    x->rows = sf_priv_zero(products, sizeof *x->rows);
    x->values = sf_priv_zero(products, sizeof *x->values);
    if (ctx->request->explain || ctx->request->provenance)
        x->causes = sf_priv_zero(n, sizeof *x->causes);
    if (ctx->request->shared.directory && ctx->request->mode != SF_PLAN)
        x->receipts = sf_priv_zero(n, sizeof *x->receipts);
    if (ctx->request->mode == SF_VERIFY)
        x->comparison = sf_priv_zero(n, sizeof *x->comparison);
    x->discovered = sf_priv_zero(n, sizeof *x->discovered);
    x->undo = sf_priv_zero(products, sizeof *x->undo);
    x->degree = sf_priv_zero(n, sizeof *x->degree);
    x->queue = sf_priv_zero(n, sizeof *x->queue);
    x->jobs = sf_priv_zero(jobs, sizeof *x->jobs);
    if (ctx->request->distributed)
        x->busy = sf_priv_zero(ctx->request->distributed->n, sizeof *x->busy);
}
static void sfz_execution_free(SF_Execution *x, size_t n) {
    for (size_t i = 0; i < n; i++)
        free(x->discovered[i].v);
    free(x->names.index.v);
    sf_arena_free(&x->names.storage);
    sfz_values_free(&x->extra);
    free(x->discovered);
    free(x->undo);
    free(x->rows);
    free(x->values);
    free(x->comparison);
    free(x->receipts);
    free(x->jobs);
    sf_arena_free(&x->scratch);
    free(x->busy);
    free(x->causes);
    free(x->queue);
    free(x->degree);
}
static void sfz_advance(const sfz_Graph *g, SF_Execution *x, size_t i) {
    x->done++;
    for (size_t j = g->offset[i]; j < g->offset[i + 1]; j++) {
        size_t dst = g->edges[j];
        if (g->wanted[dst] && !--x->degree[dst])
            x->queue[x->tail++] = dst;
    }
}
/* One action and one dependency list per task. The inventory records each
   product separately so a consumer never depends on unrelated siblings. */
static bool sfz_resolve(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x, size_t i) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i];
    sfz_Record *first = x->rows + base;
    if (!sfz_action(ctx, i, e, x->values, &x->extra, first, SFZ_LOCAL))
        return false;
    for (size_t u = base + 1; u < g->first[i + 1]; u++) {
        x->rows[u].evidence.action = first->evidence.action;
        x->rows[u].evidence.complete = first->evidence.complete;
    }
    return true;
}
static bool sfz_discover(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x,
                         const sfz_Job *job) {
    size_t i = job->task;
    sfz_Record *row = x->rows + ctx->graph->first[i];
    SF_Paths *d = x->discovered + i;
    sf_priv_Stat st;
    const SF_Task *task = ctx->cfg->tasks + i;
    const SF_Distributed *pool = ctx->request->distributed;
    const char *mount = job->ticket && pool ? pool->workspace : NULL;
    if (sfz_product(job->dep, &st) != SF_REUSED || st.st_size <= 0 ||
        st.st_size > SFZ_CHECKPOINT_LIMIT)
        return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, row->path,
                         "missing or oversized dependency file");
    if (task->policy.discovery == SF_DEP_MSVC) {
        if (!sfz_msvc_read(job->dep, (size_t)st.st_size, task, mount, d, &x->names))
            return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, row->path,
                             "invalid or unsupported MSVC dependency JSON");
    } else {
        if (!sfz_depfile(job->dep, d, &x->names) || d->n > SFZ_MAX)
            return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, row->path, "invalid GNU depfile");
        if (mount) {
            size_t n = strlen(mount);
            for (size_t j = 0; j < d->n; j++) {
                const char *p = d->v[j];
                if (!strncmp(p, mount, n) && p[n] == '/') {
                    p += n + 1;
                    if (!sfz_path(p))
                        return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, p,
                                         "noncanonical worker dependency");
                    d->v[j] = sfz_intern(&x->names, p);
                }
#ifdef _WIN32
                else if (*p == '/')
                    return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, p,
                                     "worker dependency outside shared mount");
#endif
            }
        }
    }
    for (size_t j = 0; j < d->n; j++) {
        const char *p = d->v[j];
        if (sfz_declared(ctx, i, p))
            continue;
        if (!sfz_external_dependency(ctx, p))
            return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, p,
                             "discovery conflicts with product or private state");
        const sfz_Value *v = sfz_value_at(&e->files, p);
        if ((!v || !v->hashed) && !sfz_read_input(&x->extra, p, false, true))
            return sfz_error(ctx->request, SF_DIAG_DISCOVERY, i, p, "cannot read discovered input");
    }
    row->deps = (const char *const *)d->v;
    row->count = d->n;
    return sfz_resolve(ctx, e, x, i) && row->evidence.complete;
}
static bool sfz_validate_stage(const char *path, SF_Publication kind, sfz_Value *v) {
    if (!sfz_product_value(path, kind, v) || !v->present)
        return false;
    if (kind == SF_PROGRAM) {
        sf_priv_Stat st;
        if (sf_priv_lstat(path, &st) || st.st_size <= 0)
            return false;
#ifndef _WIN32
        if (access(path, X_OK))
            return false;
#endif
    }
    return true;
}
static bool sfz_finish(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x,
                       const sfz_Job *job, bool repair) {
    const sfz_Graph *g = ctx->graph;
    size_t i = job->task, base = g->first[i], end = g->first[i + 1];
    if (job->dep && !sfz_discover(ctx, e, x, job))
        return false;
    /* Preflight every staged sibling before replacing the first destination.
       A NULL slot is an already valid sibling during cache repair. */
    for (size_t u = base; u < end; u++) {
        const char *stage = job->stages[u - base];
        if (stage && !sfz_validate_stage(stage, g->out[u].kind, x->values + u))
            return sfz_error(ctx->request, SF_DIAG_PUBLICATION, i, g->out[u].path,
                             "missing or invalid staged product");
    }
    for (size_t u = base; u < end; u++) {
        const char *stage = job->stages[u - base];
        if (!stage)
            continue;
        sfz_Record *row = x->rows + u;
        sfz_Value *v = x->values + u;
        if (!sfz_install(g->out + u, stage, x->undo + u))
            return sfz_error(ctx->request, SF_DIAG_PUBLICATION, i, row->path,
                             "cannot install product");
        /* Trees contain the published path. A rename also changes ctime. */
        if (row->kind == SF_TREE) {
            if (x->receipts && x->receipts[i].executed && !ctx->request->shared.read_only)
                x->undo[u].inventory = sf_priv_zero(1, sizeof(sfz_Inventory));
            if (!sfz_observe_product(row->path, row->kind, v, x->undo[u].inventory) || !v->present)
                return false;
        } else {
            sf_priv_Stat st;
            if (sfz_product(row->path, &st) != SF_REUSED)
                return false;
            sfz_stamp(&st, SF_REUSED, v->stamp.bytes);
        }
        x->undo[u].repaired = repair;
        row->evidence.product = v->value;
        row->evidence.present = true;
    }
    x->changed = true;
    if (!repair) {
        for (size_t u = base; u < end; u++) {
            x->rows[u].scope = e->scope;
            x->rows[u].provisional = ctx->request->fast;
        }
        x->history_dirty = true;
    }
    return true;
}
static bool sfz_prepare_row(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x, size_t i,
                            SF_FpDiag *why) {
    const sfz_Graph *g = ctx->graph;
    const SF_Task *t = ctx->cfg->tasks + i;
    size_t base = g->first[i], end = g->first[i + 1];
    const sfz_Record *prev = sfz_previous(ctx->history, g->out[base].path);
    if (prev)
        x->rows[base].detail = prev->detail;
    if (prev && (!prev->provisional || ctx->request->fast) && t->policy.discovery != SF_DEP_NONE) {
        x->rows[base].deps = prev->deps;
        x->rows[base].count = prev->count;
    }
    for (size_t u = base; u < end; u++) {
        sfz_Record *r = x->rows + u;
        r->kind = g->out[u].kind;
        r->path = g->out[u].path;
        r->evidence.product = e->products[u].value;
        r->evidence.present = e->products[u].present;
        x->values[u] = e->products[u];
    }
    if (!sfz_resolve(ctx, e, x, i)) {
        *why = (SF_FpDiag){SF_PENDING, SF_BLOCKED};
        return false;
    }
    *why = (SF_FpDiag){SF_REUSED, SF_MATCH};
    for (size_t u = base; u < end; u++) {
        sfz_Record *r = x->rows + u;
        const sfz_Record *old = sfz_previous(ctx->history, r->path);
        if (old) {
            /* A different task can dirty this checkpoint even on a hit. */
            r->scope = old->scope;
            r->provisional = old->provisional;
            if (old->provisional && !ctx->request->fast) {
                *why = (SF_FpDiag){SF_PENDING, SF_PROVISIONAL};
                break;
            }
        }
        if (!sfz_scope_matches(old, e->scope)) {
            *why = (SF_FpDiag){SF_PENDING, SF_ACTION_CHANGED};
            break;
        }
        SF_FpDiag d = sf_decide(&r->evidence, old ? &old->evidence : NULL);
        if (d.result == SF_REUSED)
            continue;
        /* Explain the first damaged sibling. A later incompatible history
           still vetoes repair of the whole group. */
        if (d.reason != SF_MISSING && d.reason != SF_PRODUCT_CHANGED) {
            *why = d;
            break;
        }
        if (why->result == SF_REUSED)
            *why = d;
    }
    if (t->policy.always_run)
        *why = (SF_FpDiag){SF_PENDING, SF_FORCED};
    else if (!x->rows[base].evidence.complete && t->policy.discovery != SF_DEP_NONE)
        *why = (SF_FpDiag){SF_PENDING, SF_ACTION_CHANGED};
    return true;
}
static void sfz_block_outputs(const sfz_Graph *g, SF_Execution *x, size_t i) {
    for (size_t u = g->first[i]; u < g->first[i + 1]; u++)
        x->values[u].present = false;
}
static bool sfz_restore_group(const SF_Context *ctx, const SF_Execution *x, sfz_Job *job) {
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[job->task];
    for (size_t u = base; u < g->first[job->task + 1]; u++) {
        const sfz_Record *r = x->rows + u;
        const sfz_Record *old = sfz_previous(ctx->history, r->path);
        if (!old)
            return false;
        if (sf_decide(&r->evidence, &old->evidence).result == SF_REUSED)
            continue;
        char **stage = job->stages + (u - base);
        if (r->kind == SF_TREE || !(*stage = sfz_stage_product(g->out + u)) ||
            !sfz_restore(ctx, old->evidence.product, *stage))
            return false;
    }
    return true;
}
