static bool sfz_admit(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x,
                      SF_Report *report, size_t i) {
    const SF_Request *r = ctx->request;
    const sfz_Graph *g = ctx->graph;
    size_t base = g->first[i], n = g->first[i + 1] - base;
    const char *path = g->out[base].path;
    SF_FpDiag why;
    bool ready = sfz_prepare_row(ctx, e, x, i, &why);
    if (r->mode == SF_PLAN && why.reason == SF_INCOMPLETE)
        why.result = SF_PENDING;
    if (x->causes) {
        SF_FpDiag decision = (r->mode == SF_REBUILD || r->mode == SF_VERIFY)
                                 ? (SF_FpDiag){SF_PENDING, SF_FORCED}
                                 : why;
        if (!sfz_describe(ctx, e, x, i, decision))
            return false;
    }
    if (r->mode == SF_PLAN) {
        sfz_emit(r, SF_EV_PLAN, i, path, sf_reason(why.reason), why.result);
        if (why.result == SF_REUSED)
            report->reused++;
        else {
            report->pending++;
            sfz_block_outputs(g, x, i);
        }
        sfz_advance(g, x, i);
        return true;
    }
    if (!ready || why.result == SF_ERROR)
        return sfz_error(r, SF_DIAG_PROCESS, i, path, sf_reason(why.reason));
    if (r->mode == SF_REBUILD || r->mode == SF_VERIFY)
        why = (SF_FpDiag){SF_PENDING, SF_FORCED};
    if (why.result == SF_REUSED) {
        report->reused++;
        sfz_emit(r, SF_EV_REUSE, i, path, sf_reason(why.reason), 0);
        sfz_advance(g, x, i);
        return true;
    }
    sfz_Job *j = x->jobs + x->active;
    if (r->cache && (why.reason == SF_MISSING || why.reason == SF_PRODUCT_CHANGED)) {
        *j = (sfz_Job){.task = i, .stages = sf_priv_zero(n, sizeof(char *))};
        bool hit = sfz_restore_group(ctx, x, j);
        bool restored = hit && sfz_finish(ctx, e, x, j, true);
        sfz_release_job(g, j);
        if (hit) {
            if (!restored)
                return sfz_error(r, SF_DIAG_CACHE, i, path, "cache installation failed");
            report->restored++;
            sfz_emit(r, SF_EV_RESTORE, i, path, sf_reason(why.reason), 0);
            sfz_advance(g, x, i);
            return true;
        }
    }
    if (x->receipts && r->mode == SF_BUILD) {
        if (sfz_portable_task(ctx, e, i)) {
            SF_Result status = sfz_shared_restore(ctx, i, e, x);
            if (status == SF_ERROR)
                return sfz_error(r, SF_DIAG_CACHE, i, path, "shared cache installation failed");
            if (status == SF_EXECUTED) {
                report->restored++;
                sfz_origin(x, base, SF_ORIGIN_SHARED, NULL);
                report->shared_hits++;
                sfz_emit(r, SF_EV_RESTORE, i, path, "shared cache", 0);
                sfz_advance(g, x, i);
                return true;
            }
            report->shared_misses++;
        } else
            report->shared_skipped++;
    }
    *j = (sfz_Job){.task = i, .stages = sf_priv_zero(n, sizeof(char *))};
    for (size_t h = 0; h < n; h++)
        if (!(j->stages[h] = sfz_stage_product(g->out + base + h))) {
            sfz_release_job(g, j);
            return sfz_error(r, SF_DIAG_PUBLICATION, i, g->out[base + h].path,
                             "cannot stage output");
        }
    const SF_Distributed *d = r->distributed;
    const char *host = ctx->cfg->tasks[i].policy.execution.host;
    if (d) {
        j->worker = sfz_choose_worker(d, x->busy, x->next_worker);
        if (j->worker == SIZE_MAX) {
            sfz_release_job(g, j);
            return sfz_error(r, SF_DIAG_PROCESS, i, path, "no free worker");
        }
        host = d->workers[j->worker].host;
    }
    if (!sfz_start(ctx, e, j, &x->scratch)) {
        sfz_release_job(g, j);
        return sfz_error(r, SF_DIAG_PROCESS, i, path, "cannot launch command");
    }
    if (d) {
        x->busy[j->worker]++;
        x->next_worker = (j->worker + 1) % d->n;
    }
    if (r->fast)
        x->rows[base].detail = NULL;
    else
        sfz_origin(x, base, host ? SF_ORIGIN_SSH : SF_ORIGIN_LOCAL, host);
    if (host)
        report->remote_dispatches++;
    else
        report->local_dispatches++;
    if (d || host)
        sfz_emit(r, SF_EV_DISPATCH, i, path, host ? host : "local", 0);
    x->active++;
    report->started++;
    if (x->receipts)
        x->receipts[i].executed = true;
    sfz_emit(r, SF_EV_START, i, path, sf_reason(why.reason), 0);
    return true;
}
static bool sfz_cancelled(const SF_Request *r) {
    return r->cancelled && r->cancelled(r->user);
}
static bool sfz_execute(const SF_Context *ctx, const SF_ObsEpoch *e, SF_Execution *x, size_t cap,
                        SF_Report *report) {
    const SF_Request *r = ctx->request;
    const sfz_Graph *g = ctx->graph;
    size_t n = ctx->cfg->count;
    memcpy(x->degree, g->degree, n * sizeof *x->degree);
    for (size_t i = 0; i < n; i++)
        if (g->wanted[i] && !x->degree[i])
            x->queue[x->tail++] = i;
    bool failed = false, stop = false;
    size_t head = 0;
    while ((!stop && head < x->tail) || x->active) {
        while (!stop && head < x->tail && x->active < cap) {
            if (sfz_cancelled(r)) {
                stop = failed = true;
                break;
            }
            size_t i = x->queue[head++];
            if (!sfz_admit(ctx, e, x, report, i)) {
                report->failed++;
                failed = true;
                stop = r->provenance || !r->keep_going;
            }
        }
        if (!x->active)
            break;
        size_t k = 0;
        int code = -1;
        bool collected = sfz_wait_any(x->jobs, x->active, &k, &code);
        bool wait_failed = !collected;
        if (wait_failed) {
            stop = failed = true;
            /* A second wait is only for cleanup. It cannot undo the error. */
            size_t task = x->active == 1 ? x->jobs[0].task : SIZE_MAX;
            const char *path = task == SIZE_MAX ? NULL : g->out[g->first[task]].path;
            sfz_error(r, SF_DIAG_PROCESS, task, path, "cannot collect child process status");
            k = 0;
            if (x->jobs[0].p.handle)
                collected = sf_process_wait(&x->jobs[0].p, &code);
        }
        sfz_Job job = x->jobs[k];
        if (x->busy)
            x->busy[job.worker]--;
        x->jobs[k] = x->jobs[--x->active];
        size_t i = job.task;
        const char *path = g->out[g->first[i]].path;
        bool ack = sfz_confirmed(&job);
        bool ok = collected && !code && ack && !stop && sfz_finish(ctx, e, x, &job, false);
        sfz_emit(r, SF_EV_FINISH, i, path, ok ? "complete" : "not admitted for publication", code);
        if (ok)
            sfz_advance(g, x, i);
        else {
            if (!ack) {
                report->remote_uncertain++;
                sfz_error(r, SF_DIAG_REMOTE, i, job.ticket,
                          "remote completion unconfirmed; workspace fenced");
            } else if (!stop)
                sfz_error(r, SF_DIAG_PROCESS, i, path,
                          code ? "command failed" : "invalid task result");
            if (!stop || code || wait_failed)
                report->failed++;
            failed = true;
            stop = stop || !ack || !r->keep_going;
        }
        sfz_release_job(g, &job);
    }
    if (sfz_cancelled(r))
        return sfz_error(r, SF_DIAG_CANCELLED, SIZE_MAX, NULL, "cancelled");
    return !failed && x->done == g->count;
}
