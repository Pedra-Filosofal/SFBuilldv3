/* Collect exactly one of our active children. Never waitpid(-1) or
   install a process-wide signal handler: the caller can own other children.
   Keep the job intact until its exit status has been collected. */
#if defined(__linux__) && defined(SYS_pidfd_open)
extern long syscall(long, ...); /* exposed even with strict C feature macros */
/* PID file descriptors wait for exactly this build's children without reaping
   unrelated children owned by the embedding process. */
static int sfz_wait_linux(sfz_Job *jobs, size_t active, size_t *index) {
    struct pollfd *p = sf_priv_zero(active, sizeof *p);
    size_t opened = 0;
    for (; opened < active; ++opened) {
        int fd = (int)syscall(SYS_pidfd_open, (pid_t)jobs[opened].p.handle, 0);
        if (fd < 0)
            break;
        p[opened].fd = fd;
        p[opened].events = POLLIN;
    }
    if (opened != active) {
        for (size_t i = 0; i < opened; ++i)
            close(p[i].fd);
        free(p);
        return 0; /* unavailable on this kernel: caller falls back to polling */
    }
    int r;
    do
        r = poll(p, (nfds_t)active, -1);
    while (r < 0 && errno == EINTR);
    int found = -1;
    if (r > 0)
        for (size_t i = 0; i < active; ++i)
            if (p[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                found = (int)i;
                break;
            }
    for (size_t i = 0; i < active; ++i)
        close(p[i].fd);
    free(p);
    if (r < 0)
        return -1;
    if (found >= 0) {
        *index = (size_t)found;
        return 1;
    }
    return 0;
}
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
static int sfz_wait_kqueue(sfz_Job *jobs, size_t active, size_t *index) {
    int q = kqueue();
    if (q < 0)
        return 0;
    struct kevent *ev = sf_priv_zero(active, sizeof *ev);
    for (size_t i = 0; i < active; ++i)
        EV_SET(ev + i, (uintptr_t)jobs[i].p.handle, EVFILT_PROC, EV_ADD | EV_ENABLE | EV_ONESHOT,
               NOTE_EXIT, 0, 0);
    int r = kevent(q, ev, (int)active, ev, (int)active, NULL);
    /* The aliased changelist can be partially consumed. Poll only our
       children once, then rebuild the queue on the next wait iteration. */
    if (r < 0 && errno == EINTR)
        r = 0;
    int found = -1;
    if (r > 0)
        for (int i = 0; i < r; ++i)
            for (size_t j = 0; j < active; ++j)
                if (!(ev[i].flags & EV_ERROR) &&
                    (uintptr_t)jobs[j].p.handle == (uintptr_t)ev[i].ident) {
                    found = (int)j;
                    break;
                }
    close(q);
    free(ev);
    if (r < 0)
        return -1;
    if (found >= 0) {
        *index = (size_t)found;
        return 1;
    }
    return 0;
}
#endif
static bool sfz_wait_any(sfz_Job *jobs, size_t active, size_t *index, int *code) {
    if (!active)
        return false;
    if (active == 1) {
        *index = 0;
        return sf_process_wait(&jobs[0].p, code);
    }
    unsigned wait_ms = 1;
    for (;;) {
#ifdef _WIN32
        /* With more handles than Windows can wait on, probe every group
           before pausing. No group can block collection from another. */
        HANDLE handles[MAXIMUM_WAIT_OBJECTS];
        DWORD timeout = active <= MAXIMUM_WAIT_OBJECTS ? INFINITE : 0;
        for (size_t base = 0; base < active; base += MAXIMUM_WAIT_OBJECTS) {
            size_t left = active - base;
            DWORD n = left > MAXIMUM_WAIT_OBJECTS ? MAXIMUM_WAIT_OBJECTS : (DWORD)left;
            for (DWORD i = 0; i < n; ++i)
                handles[i] = (HANDLE)jobs[base + i].p.handle;
            DWORD result = WaitForMultipleObjects(n, handles, FALSE, timeout);
            if (result == WAIT_TIMEOUT)
                continue;
            if (result - WAIT_OBJECT_0 >= n)
                return false;
            *index = base + (result - WAIT_OBJECT_0);
            return sf_process_wait(&jobs[*index].p, code);
        }
#else
        /* POSIX has no portable blocking wait for a specified set of PIDs. */
#if defined(__linux__) && defined(SYS_pidfd_open)
        {
            int k = sfz_wait_linux(jobs, active, index);
            if (k > 0)
                return sf_process_wait(&jobs[*index].p, code);
            if (k < 0)
                return false;
        }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
        {
            int k = sfz_wait_kqueue(jobs, active, index);
            if (k > 0)
                return sf_process_wait(&jobs[*index].p, code);
            if (k < 0)
                return false;
        }
#endif
        for (size_t i = 0; i < active; ++i) {
            bool done;
            if (!sf_process_poll(&jobs[i].p, &done, code))
                return false;
            if (done) {
                *index = i;
                return true;
            }
        }
#endif
        sfz_pause(wait_ms);
        if (wait_ms < 16)
            wait_ms *= 2;
    }
}
