#include "faults.h"
#include <assert.h>

static bool cancelled, rollback;
static size_t active, peak, errors, warnings, accepts, commits;
static size_t event_accepts, event_commits, crash_event_nth;
static int crash_event = -1;
static bool stop(void *user) {
    (void)user;
    return cancelled;
}
static void event(void *user, const SF_Event *e) {
    (void)user;
    if (e->kind == SF_EV_START) {
        active++;
        if (peak < active)
            peak = active;
    } else if (e->kind == SF_EV_FINISH) {
        assert(active);
        active--;
        if (hit(FINISH))
            cancelled = true;
    } else if (e->kind == SF_EV_ACCEPT) {
        accepts++;
        event_accepts++;
        if ((int)e->kind == crash_event && event_accepts == crash_event_nth)
            abrupt();
        if (hit(ACCEPT))
            cancelled = true;
        if (rollback) {
            cancelled = true;
            selected = MOVE;
            calls[MOVE] = 0;
            crash_calls[CRASH_ROLLBACK_MOVE] = 0;
            crash_calls[CRASH_ROLLBACK_MOVED] = 0;
        }
    } else if (e->kind == SF_EV_COMMIT) {
        commits++;
        event_commits++;
        if ((int)e->kind == crash_event && event_commits == crash_event_nth)
            abrupt();
    } else if (e->kind == SF_EV_ERROR || e->kind == SF_EV_WARNING) {
        errors += e->kind == SF_EV_ERROR;
        warnings += e->kind == SF_EV_WARNING;
        fprintf(stderr, "%s %s %s\n", sf_diagnostic(e->diagnostic), e->path ? e->path : "-",
                e->message ? e->message : "-");
    }
}
int main(int argc, char **argv) {
    assert(argc >= 12);
    const char *worker = argv[1], *flavor = argv[2], *mode = argv[4];
    bool wide = atoi(argv[3]) != 0;
    rollback = !strcmp(mode, "rollback");
    const char *extra = wide ? "out/right" : "out/q";
    SF_Output pair[] = {{"out/p", SF_FILE}, {"out/q", SF_FILE}};
    /* Reverse declaration order, a multi-output producer, two independent
       roots, a changing dependency and a discovered header. */
    SF_Task tasks[] = {{.output = "out/final",
                        .inputs = SF_ARGS("out/join", "out/q"),
                        .argv = SF_ARGS(worker, "F", "{out}", "out/join", "out/q")},
                       {.output = "out/join",
                        .inputs = SF_ARGS("out/p", extra),
                        .argv = SF_ARGS(worker, "J", "{out}", "out/p", extra)},
                       {.outputs = pair,
                        .output_count = 2,
                        .inputs = SF_ARGS("src/left", "src/selector"),
                        .argv = SF_ARGS(worker, "pair", "{out}", "{out:1}", "{dep}"),
                        .policy.discovery = SF_DEP_GNU},
                       {.output = "out/right",
                        .inputs = SF_ARGS("src/right"),
                        .argv = SF_ARGS(worker, flavor, "{out}", "src/right")}};
    const char *empty[] = {NULL};
    SF_Config c = {.state = "db",
                   .tasks = tasks,
                   .count = SF_COUNT_OF(tasks),
                   .roots = SF_ARGS("src"),
                   .environment = empty};
    SF_Request r = {.jobs = (size_t)atoi(argv[5]),
                    .targets = *argv[6] ? SF_ARGS(argv[6]) : NULL,
                    .cache = atoi(argv[7]) != 0,
                    .fast = !strcmp(mode, "fast"),
                    .mode = !strcmp(mode, "verify")                ? SF_VERIFY
                            : rollback || !strcmp(mode, "rebuild") ? SF_REBUILD
                            : !strcmp(mode, "plan")                ? SF_PLAN
                            : !strcmp(mode, "clean")               ? SF_CLEAN
                                                                   : SF_BUILD,
                    .observer.emit = event,
                    .cancelled = stop};
    if (*argv[8])
        r.shared = (SF_SharedCache){.directory = argv[8], .scope = "stress-v1"};
    for (size_t i = 0; i < POINT_COUNT; i++)
        if (!strcmp(argv[9], names[i]))
            selected = (enum Point)i;
    nth = (size_t)atoi(argv[10]);
    if (argc > 12 && *argv[12]) {
        const char *name = argv[12];
        for (size_t i = 0; i < CRASH_POINT_COUNT; i++)
            if (!strcmp(name, crash_names[i]))
                crash_selected = (enum CrashPoint)i;
        if (!strcmp(name, "accept"))
            crash_event = SF_EV_ACCEPT;
        else if (!strcmp(name, "commit"))
            crash_event = SF_EV_COMMIT;
        else if (crash_selected == CRASH_POINT_COUNT) {
            fprintf(stderr, "unknown crash point %s\n", name);
            return 2;
        }
        if (argc > 13) {
            crash_nth = (size_t)strtoull(argv[13], NULL, 10);
            crash_event_nth = crash_nth;
        }
    }
    if (*argv[11]) {
        FILE *ready = fopen(argv[11], "wb");
        assert(ready && !fclose(ready));
    }
    SF_Report q = sf_build(&c, r);
    assert(!active && peak <= r.jobs && commits == q.commits);
    printf("{\"result\":%d,\"started\":%zu,\"reused\":%zu,\"restored\":%zu,\"shared\":%zu,"
           "\"commits\":%zu,\"accepts\":%zu,\"peak\":%zu,\"errors\":%zu,\"warnings\":%zu,"
           "\"failed\":%zu,\"injected\":%d,\"calls\":{",
           (int)q.result, q.started, q.reused, q.restored, q.shared_hits, q.commits, accepts, peak,
           errors, warnings, q.failed, injected);
    for (size_t i = 0; i < POINT_COUNT; i++)
        printf("%s\"%s\":%zu", i ? "," : "", names[i], calls[i]);
    printf("},\"crash_calls\":{");
    for (size_t i = 0; i < CRASH_POINT_COUNT; i++)
        printf("%s\"%s\":%zu", i ? "," : "", crash_names[i], crash_calls[i]);
    printf("},\"event_calls\":{\"accept\":%zu,\"commit\":%zu}}\n", event_accepts,
           event_commits);
    return q.result == SF_ERROR ? 1 : 0;
}
