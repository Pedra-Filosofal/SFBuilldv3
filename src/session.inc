/* Collect a new independent epoch and recompute every demanded action with
   actual published inputs. Nothing in E1 borrows an observation from E0. */
static bool sfz_accept_round(const SF_Context *c, const SF_ObsEpoch *before, SF_Execution *x) {
    SF_ObsEpoch after = {0};
    bool ok = sfz_observe(c, &after, x->rows);
    const sfz_Graph *g = c->graph;
    size_t count = g->wanted_products, at = 0;
    size_t detail_budget = SFZ_MAX / sizeof(SF_Digest);
    SF_Evidence *produced = sf_priv_zero(count, sizeof *produced);
    SF_Evidence *current = sf_priv_zero(count, sizeof *current);
    for (size_t i = 0; ok && i < c->cfg->count; i++)
        if (c->graph->wanted[i]) {
            sfz_Record row = x->rows[g->first[i]];
            ok = sfz_action(c, i, &after, NULL, NULL, &row, SFZ_LOCAL);
            for (size_t u = g->first[i]; u < g->first[i + 1]; u++) {
                produced[at] = x->rows[u].evidence;
                current[at] = row.evidence;
                current[at].present = after.products[u].present;
                current[at].product = after.products[u].value;
                at++;
            }
            if (ok && x->history_dirty)
                sfz_capture_detail(c, &after, x, i, &detail_budget);
            if (ok && x->receipts)
                ok = sfz_shared_accept(c, i, &after, x);
            if (ok && x->comparison) {
                ok = sfz_action(c, i, &after, NULL, NULL, &row, SFZ_COMPARE);
                x->comparison[i] = row.evidence.action;
            }
        }
    SF_Acceptance check = {before->stability,
                           after.stability,
                           produced,
                           current,
                           count,
                           ok && at == count && !sfz_cancelled(c->request),
                           sfz_fenced(c->guard)};
    SF_FpDiag diag = sf_accept(&check);
    free(current);
    free(produced);
    sfz_epoch_free(&after);
    if (diag.result != SF_EXECUTED)
        return sfz_error(c->request, SF_DIAG_ACCEPTANCE, SIZE_MAX, NULL, sf_reason(diag.reason));
    sfz_emit(c->request, SF_EV_ACCEPT, SIZE_MAX, NULL, "stable", 0);
    return true;
}
static bool sfz_inspect(const SF_Context *c, const SF_ObsEpoch *e, SF_Execution *x) {
    const SF_Request *r = c->request;
    const sfz_Graph *g = c->graph;
    unsigned char *impact = sf_priv_zero(c->cfg->count, 1);
    for (size_t k = 0; k < c->cfg->count; k++) {
        size_t i = c->graph->order[k];
        if (!c->graph->wanted[i])
            continue;
        const SF_Task *t = c->cfg->tasks + i;
        SF_FpDiag why;
        sfz_prepare_row(c, e, x, i, &why);
        bool valid = why.result == SF_REUSED;
        const sfz_Record *first = x->rows + g->first[i];
        if (!valid)
            sfz_block_outputs(g, x, i);
        unsigned char level = 0;
        if (r->mode == SF_GRAPH)
            for (size_t u = g->first[i]; u < g->first[i + 1]; u++)
                sfz_emit(r, SF_EV_PRODUCT, i, g->out[u].path, sf_reason(why.reason), 0);
        for (size_t j = 0; t->inputs && t->inputs[j]; j++) {
            const char *s = t->inputs[j];
            if (r->mode == SF_GRAPH)
                sfz_emit(r, SF_EV_INPUT, i, s, NULL, 0);
            else if (!strcmp(s, r->query))
                level = 2;
            size_t from = sfz_owner(g, s);
            if (from != SIZE_MAX && r->mode == SF_IMPACT && impact[from] > level)
                level = impact[from];
        }
        if (valid) {
            for (size_t j = 0; j < first->count; j++) {
                const char *s = first->deps[j];
                if (sfz_declared(c, i, s))
                    continue;
                if (r->mode == SF_GRAPH)
                    sfz_emit(r, SF_EV_DISCOVERED, i, s, NULL, 0);
                else if (!strcmp(s, r->query))
                    level = 2;
            }
        } else if (!level && t->policy.discovery != SF_DEP_NONE)
            level = 1;
        impact[i] = level;
        if (level && r->mode != SF_GRAPH)
            for (size_t u = g->first[i]; u < g->first[i + 1]; u++)
                sfz_emit(r, level == 2 ? SF_EV_AFFECTED : SF_EV_POSSIBLE, i, g->out[u].path, NULL,
                         0);
    }
    free(impact);
    return true;
}
static bool sfz_clean_history(const SF_Context *c, const char *path) {
    const sfz_History *h = c->history;
    const SF_Request *r = c->request;
    /* Complete preflight before removing any output. Refuse modified products. */
    for (size_t i = 0; i < h->count; i++) {
        const sfz_Record *row = h->rows + i;
        sfz_Value v;
        if (!sfz_safe_product(c->cfg, row->path) || sfz_ancestor(&h->index, row->path) ||
            !sfz_product_value(row->path, row->kind, &v) ||
            (v.present && !sfz_equal(v.value, row->evidence.product)))
            return sfz_error(r, SF_DIAG_OWNERSHIP, SIZE_MAX, row->path,
                             "unsafe or modified product; clean refused");
    }
    for (size_t i = 0; i < h->count; i++) {
        const sfz_Record *row = h->rows + i;
        if (!sfz_delete(row->path, row->kind))
            return sfz_error(r, SF_DIAG_OPERATION, SIZE_MAX, row->path, "clean failed");
        sfz_emit(r, SF_EV_REMOVE, SIZE_MAX, row->path, NULL, 0);
    }
    return sfz_remove(path);
}
static bool sfz_run_rounds(const SF_Context *ctx, const char *path, size_t cap, SF_Report *rep,
                           bool *rollback_clean) {
    const SF_Request *r = ctx->request;
    const SF_Config *cfg = ctx->cfg;
    const sfz_Graph *g = ctx->graph;
    if (cap > ctx->graph->count)
        cap = ctx->graph->count;
    SF_Execution rounds[2] = {{0}};
    size_t count = r->mode == SF_VERIFY ? 2 : 1;
    bool inspect = r->mode == SF_GRAPH || r->mode == SF_IMPACT || r->mode == SF_CONSUMERS;
    bool readonly = inspect || r->mode == SF_PLAN;
    bool ok = true;
    bool rollback = true;
    for (size_t k = 0; ok && k < count; k++) {
        SF_Execution *x = rounds + k;
        sfz_execution_init(x, ctx, cap);
        SF_ObsEpoch e = {0};
        /* Round two owns its predecessor's staged products even before the
           first checkpoint. Confirm them before overwriting anything. */
        ok = sfz_observe(ctx, &e, k ? rounds[0].rows : NULL);
        if (ok && k) {
            for (size_t u = 0; u < g->products; u++) {
                const sfz_Product *o = g->out + u;
                if (g->wanted[o->owner] &&
                    (!e.products[u].present ||
                     !sfz_equal(e.products[u].value, rounds[0].rows[u].evidence.product))) {
                    ok = sfz_error(r, SF_DIAG_ACCEPTANCE, o->owner, o->path,
                                   "product changed between rounds");
                    break;
                }
            }
        }
        if (ok && k == 0 && !readonly && !sfz_claims_save(cfg->state, g))
            ok = sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, cfg->state,
                           "cannot record in-flight product ownership");
        if (ok) {
            if (inspect)
                ok = sfz_inspect(ctx, &e, x);
            else
                ok = sfz_execute(ctx, &e, x, cap, rep);
        }
        if (ok && !r->fast && (!readonly || (ctx->certifying && !rep->pending)))
            ok = sfz_accept_round(ctx, &e, x);
        sfz_epoch_free(&e);
    }
    if (ok && count == 2) {
        for (size_t u = 0; u < g->products; u++) {
            const sfz_Product *o = g->out + u;
            size_t i = o->owner;
            if (g->wanted[i] && (!sfz_equal(rounds[0].comparison[i], rounds[1].comparison[i]) ||
                                 !sfz_equal(rounds[0].rows[u].evidence.product,
                                            rounds[1].rows[u].evidence.product))) {
                ok = sfz_error(r, SF_DIAG_ACCEPTANCE, i, o->path, "verification mismatch");
                break;
            }
        }
    }
    SF_Execution *last = rounds + count - 1;
    if (ok && !readonly && (last->changed || r->fast) &&
        (sfz_cancelled(r) || !sfz_fenced(ctx->guard)))
        ok = sfz_error(r, SF_DIAG_ACCEPTANCE, SIZE_MAX, path, "commit cancelled or fenced");
    if (ok && !readonly && last->changed) {
        if (last->history_dirty &&
            !sfz_save_records(path, ctx->history, last->rows, g->products, NULL))
            ok = sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, path, "checkpoint publication failed");
        else if (last->history_dirty) {
            rep->commits++;
            sfz_emit(r, SF_EV_COMMIT, SIZE_MAX, path, r->fast ? "provisional" : NULL, 0);
            if (r->cache)
                for (size_t u = 0; u < g->products; u++)
                    if (last->undo[u].installed && !last->undo[u].repaired)
                        sfz_cache_store(ctx, last->rows + u, g->out[u].owner);
            if (last->receipts && !r->shared.read_only)
                sfz_shared_publish(ctx, last, rep);
        }
    }
    bool changed = last->changed;
    for (size_t k = count; k; k--) {
        SF_Execution *x = rounds + k - 1;
        if (!x->rows)
            continue;
        if (!sfz_settle(ctx, x->undo, ok))
            rollback = false;
        sfz_execution_free(x, cfg->count);
    }
    if (rollback_clean)
        *rollback_clean = rollback;
    if (!rollback)
        ok = false;
    if (ok)
        rep->result = rep->pending ? SF_PENDING : changed ? SF_EXECUTED : SF_REUSED;
    return ok;
}
/* A certificate covers exactly the current product set. Membership, types
   and the location of depfile evidence are checked before any observation. */
static bool sfz_claim_shape(const SF_Context *ctx, const SF_Certificate *c) {
    const sfz_Graph *g = ctx->graph;
    if (c->claims.count != g->products ||
        !sfz_equal(c->binding, sfz_binding(ctx->cfg, ctx->request)))
        return false;
    for (size_t u = 0; u < g->products; u++) {
        const sfz_Product *o = g->out + u;
        const sfz_Record *r = sfz_previous(&c->claims, o->path);
        bool deps =
            u == g->first[o->owner] && ctx->cfg->tasks[o->owner].policy.discovery != SF_DEP_NONE;
        if (!r || r->provisional || r->kind != o->kind || (r->count != 0) != deps)
            return false;
    }
    return true;
}
/* Transfer the validated dictionary, dropping retired products. The
   certificate stays valid after the caller releases its declarations. */
static SF_Certificate *sfz_issue(const SF_Context *ctx, sfz_History *h) {
    SF_Certificate *c = sf_priv_zero(1, sizeof *c);
    c->binding = sfz_binding(ctx->cfg, ctx->request);
    c->claims = *h;
    *h = (sfz_History){0};
    sfz_History *claims = &c->claims;
    free(claims->index.v);
    claims->index = (sfz_Map){0};
    size_t n = 0;
    for (size_t i = 0; i < claims->count; i++) {
        sfz_Record row = claims->rows[i];
        if (sfz_owner(ctx->graph, row.path) == SIZE_MAX) {
            free((void *)row.deps);
            continue;
        }
        row.detail = NULL;
        claims->rows[n] = row;
        sfz_insert(&claims->index, row.path, n++);
    }
    claims->count = n;
    sf_arena_free(&claims->details);
    claims->details = (SF_Arena){0};
    return c;
}

/* Decorate only the session's copy of the observer, including errors and explanations. */
typedef struct {
    SF_Observer observer;
    size_t total;
} sfz_Progress;
static void sfz_progress(void *user, const SF_Event *event) {
    const sfz_Progress *p = user;
    SF_Event e = *event;
    e.total = p->total;
    p->observer.emit(p->observer.user, &e);
}
static const char *sfz_fast_problem(const SF_Request *r) {
    if (!r->fast)
        return NULL;
    if (r->mode == SF_VERIFY)
        return "verify requires E1, remove --fast";
    if (r->mode != SF_BUILD && r->mode != SF_REBUILD && r->mode != SF_PLAN)
        return "--fast only supports build, rebuild and plan requests";
    if (r->cache || r->shared.directory || r->shared.scope || r->shared.read_only ||
        r->shared.group_access)
        return "--fast does not support local or shared caches";
    return NULL;
}
static SF_Report sfz_session(const SF_Config *cfg, SF_Request request, const SF_Certificate *proof,
                             SF_Certificate **issue) {
    SF_Report rep = {.result = SF_ERROR};
    const SF_Request *r = &request;
    bool certifying = proof || issue;
    if (certifying) {
        if (r->fast) {
            sfz_error(r, SF_DIAG_CERTIFICATE, SIZE_MAX, NULL,
                      "certificates require E1, disable fast mode");
            return rep;
        }
        if ((r->mode != SF_BUILD && r->mode != SF_PLAN) || sfz_len(r->targets) || r->provenance ||
            r->query) {
            sfz_error(r, SF_DIAG_CERTIFICATE, SIZE_MAX, NULL,
                      "expected a full-graph certificate request");
            return rep;
        }
        request.mode = SF_PLAN;
    }
    const char *problem = NULL;
    if (!cfg)
        problem = "expected an SF_Config, got NULL";
    else if (!sfz_path(cfg->state))
        problem = "state must be a nonempty canonical relative directory";
    else if ((unsigned)r->mode > SF_CONSUMERS)
        problem = "request.mode is outside the SF_Mode range";
    else if (r->provenance && r->mode != SF_PLAN)
        problem = "provenance requires SF_PLAN";
    else if (r->mode == SF_CLEAN && sfz_len(r->targets))
        problem = "SF_CLEAN operates on the full inventory and does not accept targets";
    else if ((r->mode == SF_IMPACT || r->mode == SF_CONSUMERS) && !sfz_nonempty(r->query))
        problem = "SF_IMPACT and SF_CONSUMERS require a nonempty query";
    else
        problem = sfz_fast_problem(r);
    if (problem) {
        sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, cfg ? cfg->state : NULL, problem);
        return rep;
    }
    for (size_t i = 0; cfg->roots && cfg->roots[i]; i++) {
        const char *root = cfg->roots[i];
        if (sfz_absolute(root)) {
            char *cwd = sf_cwd();
            bool safe = cwd && !sfz_overlap(root, cwd) &&
                        (!r->shared.directory || !sfz_overlap(root, r->shared.directory));
            free(cwd);
            if (safe)
                continue;
        }
        if (!sfz_path(root) || sfz_overlap(root, cfg->state)) {
            sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, cfg->roots[i],
                      "invalid or overlapping search root");
            return rep;
        }
    }
    SF_Arena arena = {0};
    sfz_Graph graph = {0};
    sfz_History history = {0};
    sfz_Claims claims = {0};
    const char *path = sf_arena_join(&arena, cfg->state, "history.sf3");
    const char *lock = sf_arena_join(&arena, cfg->state, "session.lock");
    char *workspace = r->shared.directory ? sf_cwd() : NULL;
    SF_Context ctx = {cfg,
                      &graph,
                      proof ? &proof->claims : &history,
                      r,
                      sf_arena_join(&arena, cfg->state, "pending"),
                      sf_arena_join(&arena, cfg->state, "objects"),
                      workspace,
                      certifying,
                      NULL};
    int fd = -1;
    if (!sfz_shared_config(&ctx)) {
        sfz_error(r, SF_DIAG_CACHE, SIZE_MAX, r->shared.directory,
                  "shared cache requires a scope and an absolute path outside the workspace");
        goto end;
    }
    if ((r->mode != SF_CLEAN || cfg->count) && !sfz_declare(cfg, r, &graph))
        goto end;
    sfz_Progress progress = {r->observer, graph.count};
    if (r->observer.emit && r->mode != SF_CLEAN)
        request.observer = (SF_Observer){sfz_progress, &progress};
    size_t cap = 0;
    if (!sfz_distribution(&ctx, &cap))
        goto end;
    bool read = r->mode == SF_PLAN || r->mode == SF_GRAPH || r->mode == SF_IMPACT ||
                r->mode == SF_CONSUMERS;
    sf_priv_Stat st;
    if (sfz_dirs(cfg->state, false) == SF_ERROR) {
        sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, cfg->state, "invalid state directory");
        goto end;
    }
    if (!read && (!sf_mkdirs(cfg->state) || sfz_product(lock, &st) == SF_ERROR ||
                  (fd = sf_priv_lock(lock, false, false)) < 0)) {
        sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, lock, "cannot lock state");
        goto end;
    }
    if (!sfz_fenced(ctx.guard)) {
        sfz_error(r, SF_DIAG_REMOTE, SIZE_MAX, ctx.guard, "unconfirmed remote work");
        goto end;
    }
    if (proof && !sfz_claim_shape(&ctx, proof)) {
        rep.result = SF_PENDING;
        sfz_emit(r, SF_EV_PLAN, SIZE_MAX, NULL, "certificate scope or product set changed",
                 SF_PENDING);
        goto end;
    }
    if (!proof && !sfz_load(path, &history)) {
        sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, path, "invalid or damaged V3 history");
        goto end;
    }
    if (!certifying) {
        if (!sfz_claims_load(cfg->state, &claims)) {
            sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, cfg->state,
                      "invalid or damaged in-flight ownership journal");
            goto end;
        }
        ctx.claims = &claims.index;
        if (r->mode == SF_CLEAN && !sfz_claims_cleanable(&claims, &history)) {
            sfz_error(r, SF_DIAG_CHECKPOINT, SIZE_MAX, cfg->state,
                      "interrupted products remain; run a build before clean");
            goto end;
        }
    }
    if (!sfz_ownership(&ctx))
        goto end;
    if (r->mode == SF_CLEAN) {
        if (sfz_clean_history(&ctx, path)) {
            rep.result = history.count ? SF_EXECUTED : SF_REUSED;
            sfz_claims_clear(cfg->state);
        }
    } else {
        bool rollback = true;
        bool ok = sfz_run_rounds(&ctx, path, cap, &rep, &rollback);
        if (!read) {
            if (ok)
                sfz_claims_finish(cfg->state, &claims, &history, &graph);
            else if (rollback && sfz_fenced(ctx.guard))
                sfz_claims_restore(cfg->state, &claims);
        }
    }
    if (certifying && rep.result == SF_REUSED) {
        if (sfz_cancelled(r) || !sfz_fenced(ctx.guard)) {
            sfz_error(r, SF_DIAG_CERTIFICATE, SIZE_MAX, ctx.guard,
                      "certificate check cancelled or fenced");
            rep.result = SF_ERROR;
        } else if (issue) {
            *issue = sfz_issue(&ctx, &history);
            if (!sfz_claim_shape(&ctx, *issue)) {
                sf_certificate_free(*issue);
                *issue = NULL;
                rep.result = SF_PENDING;
            }
        }
    }
end:
    if (fd >= 0)
        sf_priv_close(fd);
    free(workspace);
    sfz_graph_free(&graph);
    sfz_history_free(&history);
    sfz_claims_free(&claims);
    sf_arena_free(&arena);
    return rep;
}

SF_Report sf_build(const SF_Config *cfg, SF_Request r) {
    return sfz_session(cfg, r, NULL, NULL);
}
SF_Result sf_certify(const SF_Config *cfg, SF_Request r, SF_Certificate **out) {
    if (!out)
        return SF_ERROR;
    *out = NULL;
    return sfz_session(cfg, r, NULL, out).result;
}
SF_Result sf_check_certificate(const SF_Config *cfg, SF_Request r, const SF_Certificate *c) {
    return c ? sfz_session(cfg, r, c, NULL).result : SF_ERROR;
}
