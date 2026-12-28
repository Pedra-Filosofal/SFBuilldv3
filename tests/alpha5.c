/* POSIX checks. No external SSH server required. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static void put(const char *p, const char *s) {
    FILE *f = fopen(p, "wb");
    assert(f && fputs(s, f) >= 0 && !fclose(f));
}
static bool exists(const char *p) {
    return access(p, F_OK) == 0;
}
typedef struct {
    size_t at[10], busy[3], total, peak, tickets;
} Trace;
static void event(void *user, const SF_Event *e) {
    Trace *t = user;
    if (e->kind == SF_EV_DISPATCH) {
        size_t i = !strcmp(e->message, "local") ? 0 : !strcmp(e->message, "w1") ? 1 : 2;
        assert(i != 2 || !strcmp(e->message, "w2"));
        assert(++t->busy[i] <= (i == 1 ? 2u : 1u));
        t->at[e->task] = i;
        if (++t->total > t->peak)
            t->peak = t->total;
    } else if (e->kind == SF_EV_FINISH) {
        size_t i = t->at[e->task];
        assert(t->busy[i] && t->total);
        t->busy[i]--;
        t->total--;
    } else if (e->kind == SF_EV_TICKET) {
        t->tickets++;
        assert(exists(e->path));
    }
}
static void pool(void) {
    put("ssh-test",
        "#!/bin/sh\nset -eu\n[ \"$1\" = -F ] && [ \"$2\" = 'client config' ] || exit 10\n"
        "for last do :; done\numask 077\nexec sh -c \"$last\"\n");
    assert(!chmod("ssh-test", 0755));
    const char *paths[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j"};
    SF_Task tasks[10] = {0};
    const char *const *command =
        SF_ARGS("sh", "-c", "printf %s \"$1\" > \"$2\"", "sh", "a'b $HOME; exit 1", "{out}");
    for (size_t i = 0; i < 10; i++)
        tasks[i] = (SF_Task){.output = paths[i], .argv = command};
    const SF_Config cfg = {.state = "db", .tasks = tasks, .count = 10};
    SF_Worker workers[] = {{NULL, 1}, {"w1", 2}, {"w2", 1}};
    SF_Distributed d = {.workers = workers,
                        .n = 3,
                        .identity = "sdk1",
                        .ssh = "./ssh-test",
                        .ssh_config = "client config"};
    Trace trace = {0};
    SF_Request req = {.distributed = &d, .observer = {event, &trace}, .mode = SF_PLAN};
    assert(sf_build(&cfg, req).pending == 10 && !exists("db"));
    req.mode = SF_BUILD;
    mode_t mask = umask(0027);
    SF_Report a = sf_build(&cfg, req);
    assert(a.result == SF_EXECUTED && a.started == 10 && trace.peak == 4 && !trace.total);
    assert(a.local_dispatches && a.remote_dispatches >= 3 && !a.remote_uncertain);
    assert(a.remote_dispatches == trace.tickets && a.remote_dispatches + a.local_dispatches == 10);
    for (size_t i = 0; i < 10; i++) {
        struct stat st;
        assert(!stat(paths[i], &st) && (st.st_mode & 0777) == 0640);
        char s[80];
        FILE *f = fopen(paths[i], "rb");
        assert(f && fgets(s, sizeof s, f) && !strcmp(s, command[4]) && !fclose(f));
    }
    d.ssh = "./absent";
    workers[1].slots = 5;
    a = sf_build(&cfg, req);
    assert(a.reused == 10 && !a.started && !a.remote_dispatches);
    workers[1].slots = 2;
    d.ssh = "./ssh-test";
    req.jobs = 2;
    d.identity = "sdk2";
    trace = (Trace){0};
    a = sf_build(&cfg, req);
    assert(a.started == 10 && a.result == SF_EXECUTED && trace.peak == 2 && !trace.total);
    umask(mask);
    workers[1].slots = 0;
    assert(sf_build(&cfg, req).result == SF_ERROR);
    workers[1].slots = 2;
    workers[1].host = "w2";
    assert(sf_build(&cfg, req).result == SF_ERROR);
    workers[1].host = "w1";
    tasks[2].policy.execution = (SF_Exec){"fixed", "pinned", NULL};
    assert(sf_build(&cfg, req).result == SF_ERROR);
    puts("Worker pool: live slot bounds, -j, quoting, umask, no-op, identity and invalid pools OK");
}
typedef struct {
    int seen;
    bool mutate, deny;
} Decision;
static bool stopped(void *arg, const char *path) {
    Decision *d = arg;
    d->seen++;
    assert(exists(path));
    if (d->mutate && d->seen == 2)
        put(path, "changed");
    return !d->deny || d->seen == 1;
}
static void recovery(void) {
    Decision d = {0};
    assert(sf_recover_remote("absent", NULL, NULL) == SF_REUSED && !exists("absent"));
    assert(sf_recover_remote("../bad", NULL, NULL) == SF_ERROR);
    assert(sf_mkdirs("guard/pending"));
    const char *a = "guard/pending/.sf-tmp.ABC123";
    const char *b = "guard/pending/ticket-abc321";
    const char *bad = "guard/pending/alien";
    put(a, "");
    put(b, "");
    put(bad, "");
    assert(sf_recover_remote("guard", stopped, &d) == SF_ERROR && !d.seen && exists(bad));
    assert(!remove(bad) && !remove(b) && !symlink(".sf-tmp.ABC123", b));
    assert(sf_recover_remote("guard", stopped, &d) == SF_ERROR && !d.seen);
    assert(!remove(b) && !link(a, b));
    assert(sf_recover_remote("guard", stopped, &d) == SF_ERROR && !d.seen);
    assert(!remove(b));
    put(b, "");
    assert(sf_recover_remote("guard", NULL, NULL) == SF_PENDING);
    d.deny = true;
    assert(sf_recover_remote("guard", stopped, &d) == SF_PENDING && d.seen == 2 && exists(a) &&
           exists(b));
    d = (Decision){.mutate = true};
    assert(sf_recover_remote("guard", stopped, &d) == SF_ERROR && exists(a) && exists(b));
    d = (Decision){0};
    assert(sf_recover_remote("guard", stopped, &d) == SF_ERROR && !d.seen);
    put(b, "");
    assert(sf_recover_remote("guard", stopped, &d) == SF_EXECUTED && d.seen == 2 && !exists(a) &&
           !exists(b));
    assert(sf_recover_remote("guard", NULL, NULL) == SF_REUSED);
    puts("Recovery: legacy and current guards, full preflight, partial denial, mutation and links "
         "OK");
}
static void mapped(void) {
    char *cwd = sf_cwd();
    char *alias = sf_path_join(cwd, "worker's view");
    assert(!symlink(cwd, alias));
    put("ssh-mount", "#!/bin/sh\nfor last do :; done\nexec sh -c \"$last\"\n");
    assert(!chmod("ssh-mount", 0755));
    put("source", "data");
    SF_Task task = {.output = "mapped",
                    .inputs = SF_ARGS("source"),
                    .argv = SF_ARGS("sh", "-c",
                                    "cat source > \"$1\"; printf 'sf: %s/source\\n' \"$PWD\" | sed "
                                    "'s/ /\\\\ /g; s/^sf:\\\\ /sf: /' > \"$2\"",
                                    "sh", "{out}", "{dep}"),
                    .policy.discovery = SF_DEP_GNU};
    SF_Config cfg = {.state = "map-db", .tasks = &task, .count = 1};
    SF_Worker w = {"w1", 1};
    SF_Distributed dist = {
        .workers = &w, .n = 1, .identity = "mapped", .ssh = "./ssh-mount", .workspace = alias};
    SF_Request req = {.distributed = &dist};
    assert(sf_build(&cfg, req).result == SF_EXECUTED);
    assert(sf_build(&cfg, req).result == SF_REUSED);
    sfz_History h = {0};
    assert(sfz_load("map-db/history.sf3", &h) && h.count == 1 && h.rows->count == 1 &&
           !strcmp(h.rows->deps[0], "source"));
    sfz_history_free(&h);
    assert(!unlink(alias));
    free(alias);
    free(cwd);
    puts("Mapped workspace: POSIX mount with quote/space and absolute depfile normalization OK");
}
int main(void) {
    pool();
    recovery();
    mapped();
    return 0;
}
