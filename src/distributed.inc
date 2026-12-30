/* A worker changes placement only. Its identity describes the equivalence
   class for every worker, including the coordinator's view of tools. */
static bool sfz_distribution(const SF_Context *c, size_t *cap) {
    const SF_Request *r = c->request;
    const SF_Distributed *d = r->distributed;
    if (!d) {
        *cap = r->jobs ? r->jobs : sf_cpu_count();
        return true;
    }
    if (r->mode == SF_CLEAN)
        return sfz_declaration(r, SIZE_MAX, NULL, "SF_CLEAN does not accept a worker pool");
    if (!d->n || d->n > 1024)
        return sfz_declaration(r, SIZE_MAX, NULL, "distributed.n expected 1..1024 workers, got %zu",
                               d->n);
    if (!d->workers)
        return sfz_declaration(r, SIZE_MAX, NULL, "workers expected %zu entries, got NULL", d->n);
    if (!sfz_nonempty(d->identity))
        return sfz_declaration(r, SIZE_MAX, NULL,
                               "distributed.identity expected a nonempty executor ID, got %s",
                               sfz_value_text(d->identity));
    if ((d->ssh && !*d->ssh) || (d->ssh_config && !*d->ssh_config))
        return sfz_declaration(r, SIZE_MAX, NULL,
                               "distributed.%s expected a path, got an empty string",
                               d->ssh && !*d->ssh ? "ssh" : "ssh_config");
    bool remote = false;
    size_t total = 0;
    for (size_t i = 0; i < d->n; i++) {
        const SF_Worker *w = d->workers + i;
        if (!w->slots || w->slots > SFZ_MAX - total)
            return sfz_declaration(r, SIZE_MAX, w->host,
                                   "workers[%zu].slots expected a positive count within the pool "
                                   "limit of %u, got %zu with %zu already assigned",
                                   i, SFZ_MAX, w->slots, total);
        if (w->host && !sfz_host(w->host))
            return sfz_declaration(
                r, SIZE_MAX, w->host,
                "workers[%zu].host expected a valid SSH host or NULL for local execution", i);
        for (size_t j = 0; j < i; j++) {
            const char *h = d->workers[j].host;
            if ((!h && !w->host) || (h && w->host && !strcmp(h, w->host)))
                return sfz_declaration(r, SIZE_MAX, h, "workers[%zu] duplicates workers[%zu] (%s)",
                                       i, j, h ? "SSH" : "local");
        }
        total += w->slots;
        remote |= w->host != NULL;
    }
    const char *mount = d->workspace;
    if (!remote && (mount || d->ssh || d->ssh_config))
        return sfz_declaration(r, SIZE_MAX, mount,
                               "SSH and workspace settings require a remote worker");
    if (mount && (*mount != '/' || !sfz_path(mount + 1) || strpbrk(mount, "\\:")))
        return sfz_declaration(
            r, SIZE_MAX, mount,
            "workspace expected an absolute canonical POSIX path without ':' or backslashes");
#ifdef _WIN32
    if (remote && !mount)
        return sfz_error(r, SF_DIAG_DECLARATION, SIZE_MAX, NULL,
                         "SSH needs a POSIX worker workspace on Windows");
#endif
    for (size_t i = 0; i < c->cfg->count; i++) {
        const SF_Task *t = c->cfg->tasks + i;
        const char *tool = t->argv[0];
        if (t->policy.execution.host)
            return sfz_declaration(r, i, tool, "execution.host cannot pin a task in a worker pool");
        if (remote && *tool == '-')
            return sfz_declaration(r, i, tool, "remote executable cannot start with '-'");
        if (mount && (*tool == '/' || strpbrk(tool, "\\:")))
            return sfz_declaration(r, i, tool,
                                   "mapped workspace requires a relative POSIX executable path");
    }
    *cap = r->jobs && r->jobs < total ? r->jobs : total;
    return true;
}
/* The global admission bound never exceeds the sum of slots. Choose a
   free worker by utilization, rotating ties across independent launches. */
static size_t sfz_choose_worker(const SF_Distributed *d, const size_t *busy, size_t next) {
    size_t best = SIZE_MAX;
    for (size_t k = 0; k < d->n; k++) {
        size_t j = (next + k) % d->n;
        if (busy[j] == d->workers[j].slots)
            continue;
        if (best == SIZE_MAX ||
            (uint64_t)busy[j] * d->workers[best].slots < (uint64_t)busy[best] * d->workers[j].slots)
            best = j;
    }
    return best;
}
static char *sfz_ticket(const char *guard) {
    char *path = sf_path_join(guard, "ticket-XXXXXX");
    int fd = sf_priv_temp(path);
    if (fd < 0) {
        free(path);
        return NULL;
    }
    sf_priv_close(fd);
    return path;
}
static bool sfz_ticket_name(const char *name) {
    /* Both ticket and staging names can identify zero-byte guards. */
    if (!strncmp(name, "ticket-", 7))
        name += 7;
    else if (!strncmp(name, ".sf-tmp.", 8)) {
        name += 8;
        if (strlen(name) == 23 && name[16] == '.' && strspn(name, "0123456789abcdef") == 16)
            name += 17;
    } else
        return false;
    return strlen(name) == 6 &&
           strspn(name, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == 6;
}
static bool sfz_fenced(const char *guard) {
    sf_priv_Stat st;
    SF_Result k = sf_priv_probe(guard, &st, false);
    if (k == SF_PENDING)
        return true;
    if (k == SF_ERROR || !sf_priv_isdir(st.st_mode))
        return false;
    SF_Paths names = {0};
    bool ok = sfz_list(guard, &names, NULL) && !names.n;
    sf_paths_free(&names);
    return ok;
}
/* Outstanding tickets carry no deletion instructions. Never infer safety
   from a timeout, a transport status or a dead coordinator. */
SF_Result sf_recover_remote(const char *state, SF_ConfirmStopped confirm, void *user) {
    if (!sfz_path(state))
        return SF_ERROR;
    SF_Result exists = sfz_dirs(state, false);
    if (exists != SF_REUSED)
        return exists == SF_PENDING ? SF_REUSED : SF_ERROR;
    char *lock = sf_path_join(state, "session.lock");
    char *guard = sf_path_join(state, "pending");
    int fd = -1;
    SF_Paths items = {0};
    SF_Digest *stamps = NULL;
    SF_Result result = SF_ERROR;
    sf_priv_Stat st;
    if (sfz_product(lock, &st) == SF_ERROR || (fd = sf_priv_lock(lock, false, false)) < 0)
        goto end;
    exists = sfz_dirs(guard, false);
    if (exists == SF_PENDING) {
        result = SF_REUSED;
        goto end;
    }
    if (exists != SF_REUSED || !sfz_list(guard, &items, NULL) || items.n > SFZ_MAX)
        goto end;
    if (!items.n) {
        result = SF_REUSED;
        goto end;
    }
    stamps = sf_priv_zero(items.n, sizeof *stamps);
    for (size_t i = 0; i < items.n; i++) {
        char *name = items.v[i];
        if (!sfz_ticket_name(name))
            goto end;
        items.v[i] = sf_path_join(guard, name);
        free(name);
        if (sfz_product(items.v[i], &st) != SF_REUSED || st.st_size)
            goto end;
        sfz_stamp(&st, SF_REUSED, stamps[i].bytes);
    }
    bool stopped = confirm != NULL;
    for (size_t i = 0; confirm && i < items.n; i++)
        if (!confirm(user, items.v[i]))
            stopped = false;
    if (!stopped) {
        result = SF_PENDING;
        goto end;
    }
    for (size_t i = 0; i < items.n; i++) {
        SF_Digest now;
        if (sfz_product(items.v[i], &st) != SF_REUSED || st.st_size)
            goto end;
        sfz_stamp(&st, SF_REUSED, now.bytes);
        if (!sfz_equal(stamps[i], now))
            goto end;
    }
    for (size_t i = 0; i < items.n; i++)
        if (!sfz_remove(items.v[i]))
            goto end;
    if (sfz_fenced(guard))
        result = SF_EXECUTED;
end:
    if (fd >= 0)
        sf_priv_close(fd);
    free(stamps);
    sf_paths_free(&items);
    free(guard);
    free(lock);
    return result;
}
