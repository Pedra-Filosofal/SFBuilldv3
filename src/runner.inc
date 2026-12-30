typedef struct {
    SF_Process p;
    size_t task, worker;
    char *ticket, *dep, **stages;
} sfz_Job;
static bool sfz_confirmed(const sfz_Job *job) {
    sf_priv_Stat st;
    return !job->ticket || (sf_priv_lstat(job->ticket, &st) && errno == ENOENT);
}
static void sfz_release_job(const sfz_Graph *g, sfz_Job *job) {
    bool confirmed = sfz_confirmed(job);
    if (confirmed && job->dep)
        sfz_remove(job->dep);
    size_t base = g->first[job->task];
    for (size_t u = base; u < g->first[job->task + 1]; u++) {
        char *path = job->stages[u - base];
        if (confirmed && path) {
            /* A failed command may have left a regular file instead of a tree. */
            sf_priv_Stat st;
            if (sf_priv_probe(path, &st, false) == SF_REUSED)
                sfz_delete(path, sf_priv_isdir(st.st_mode) ? SF_TREE : SF_FILE);
        }
        free(path);
    }
    free(job->stages);
    free(job->dep);
    free(job->ticket);
    *job = (sfz_Job){0};
}
static char *sfz_stage_product(const sfz_Product *o) {
    if (sfz_parent(o->path, true) == SF_ERROR)
        return NULL;
    char *path = sfz_temp(o->path, false);
#ifdef _WIN32
    if (path && o->kind == SF_PROGRAM) {
        char *exe = sfz_cat(path, ".exe", false);
        free(path);
        path = exe;
        sf_priv_Stat st;
        if (sfz_product(path, &st) != SF_PENDING) {
            free(path);
            return NULL;
        }
    }
#endif
    return path;
}
static bool sfz_start(const SF_Context *ctx, const SF_ObsEpoch *e, sfz_Job *job,
                      SF_Arena *scratch) {
    const SF_Task *t = ctx->cfg->tasks + job->task;
    const SF_Exec *x = &t->policy.execution;
    const SF_Distributed *d = ctx->request->distributed;
    const char *host = d ? d->workers[job->worker].host : x->host;
    if (t->policy.discovery != SF_DEP_NONE) {
        char *prefix = sfz_cat(ctx->graph->out[ctx->graph->first[job->task]].path, ".dep", false);
        job->dep = sfz_temp(prefix, false);
        free(prefix);
        if (!job->dep)
            return false;
    }
    size_t n = sfz_len(t->argv);
    /* Retain the first small block across dispatches, even from an empty arena. */
    if (!scratch->head)
        sfz_alloc(scratch, 1, 1);
    SF_ArenaMark mark = sf_arena_save(scratch);
    char **args = SF_ARRAY(scratch, char *, n + 1);
    for (size_t i = 0; i < n; i++) {
        const char *arg = t->argv[i];
        size_t prefix = i ? sfz_prefix(t, arg) : 0;
        const char *a = arg + prefix;
        size_t slot = i ? sfz_out_index(a) : SIZE_MAX;
        args[i] = slot != SIZE_MAX           ? job->stages[slot]
                  : i && !strcmp(a, "{dep}") ? job->dep
                                             : (char *)a;
        if (prefix) {
            char option[8] = {0};
            memcpy(option, arg, prefix);
            args[i] = sfz_arena_string(scratch, option, args[i]);
        }
    }
    if (ctx->request->command)
        ctx->request->command(ctx->request->user, job->task, (const char *const *)args);
    bool ok = false;
    if (!host) {
        ok = sf_priv_spawn(args, SF_BUILD_PRIV_NO_STREAM, SF_BUILD_PRIV_NO_STREAM,
                           SF_BUILD_PRIV_NO_STREAM, &job->p, e->inject ? e->epoch : NULL);
    } else if (sfz_host(host) && sf_mkdirs(ctx->guard)) {
        char *cwd = d && d->workspace ? sfz_dup(d->workspace) : sf_cwd();
        if (cwd && *cwd == '/' && (job->ticket = sfz_ticket(ctx->guard))) {
            char *cmd = sfz_remote_script(cwd, job->ticket, args, e->epoch, e->creation_mask);
            SF_Cmd ssh = {.arena = scratch};
            sf_cmd_append(&ssh, d && d->ssh ? d->ssh : sfz_ssh(x));
            if (d && d->ssh_config)
                sf_cmd_append(&ssh, "-F", d->ssh_config);
            sf_cmd_append(&ssh, "-n", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes",
                          "-oConnectTimeout=10", "-oServerAliveInterval=10",
                          "-oServerAliveCountMax=3", "-oClearAllForwardings=yes",
                          "-oForwardAgent=no", "-oForwardX11=no", "--", host, cmd);
            sfz_emit(ctx->request, SF_EV_TICKET, job->task, job->ticket, host, 0);
            SF_Command launch = sf_cmd_command(&ssh);
            ok = sf_process_start(&launch, &job->p);
            if (!ok) {
                sfz_remove(job->ticket);
                sfz_error(ctx->request, SF_DIAG_REMOTE, job->task, ssh.argv[0],
                          "cannot launch SSH client");
            }
            free(cmd);
        }
        free(cwd);
    }
    /* Both spawn paths consumed argv. Job-owned stages and tickets outlive it. */
    return sf_arena_rewind(scratch, mark) && ok;
}
