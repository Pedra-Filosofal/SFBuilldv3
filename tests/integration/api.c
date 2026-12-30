/* Run only in the disposable directory created by run.py. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
static void put(const char *p, const char *data) {
    FILE *f = fopen(p, "wb");
    assert(f);
    assert(fputs(data, f) >= 0);
    assert(!fclose(f));
}
static bool present(const char *path) {
    return !access(path, F_OK);
}
static void text(const char *p, const char *expect) {
    FILE *f = fopen(p, "rb");
    assert(f);
    char s[160] = {0};
    assert(fread(s, 1, sizeof s - 1, f) == strlen(expect));
    assert(!strcmp(s, expect));
    assert(!fclose(f));
}
static void pure(void) {
    unsigned cases = 0;
    for (unsigned mask = 0; mask < 256; mask++) {
        SF_Evidence a = {.complete = !!(mask & 1), .present = !!(mask & 2)};
        SF_Evidence b = {.complete = !!(mask & 4), .present = !!(mask & 8)};
        a.action.bytes[0] = !!(mask & 16);
        a.product.bytes[0] = !!(mask & 32);
        const bool equal = (mask & 63) == 15;
        SF_Acceptance t = {.produced = &a,
                           .observed = &b,
                           .count = 1,
                           .completed = !!(mask & 64),
                           .fenced = !!(mask & 128)};
        assert((sf_decide(&a, &b).result == SF_REUSED) == equal);
        assert((sf_accept(&t).result == SF_EXECUTED) == (equal && (mask & 192) == 192));
        t.context_after.bytes[5] = 1;
        assert(sf_accept(&t).result == SF_ERROR);
        cases++;
    }
    assert(sf_accept(NULL).result == SF_ERROR && sf_decide(NULL, NULL).result == SF_ERROR);
    printf("pure kernel: %u combinations\n", cases);
}
typedef struct {
    unsigned starts, finished, peak;
    bool mutate;
} Trace;
static void trace(void *v, const SF_Event *e) {
    Trace *t = v;
    if (e->kind == SF_EV_START) {
        t->starts++;
        unsigned active = t->starts - t->finished;
        if (active > t->peak)
            t->peak = active;
    }
    if (e->kind == SF_EV_FINISH) {
        t->finished++;
        if (t->mutate) {
            put("src/input", "changed during build\n");
            t->mutate = false;
        }
    }
}
static bool stop(void *v) {
    return ((Trace *)v)->starts > 0;
}
int main(void) {
    pure();
    assert(sf_mkdirs("src"));
    put("src/input", "B\nA\n");
    const char *args[] = {"sort", "-o", "{out}", "src/input", NULL};
    SF_Task t[] = {{.output = "out/copy",
                    .inputs = SF_ARGS("out/sorted"),
                    .argv = SF_ARGS("cp", "out/sorted", "{out}")},
                   {.output = "out/sorted", .inputs = SF_ARGS("src/input"), .argv = args},
                   {.output = "out/other",
                    .inputs = SF_ARGS("src/input"),
                    .argv = SF_ARGS("cp", "src/input", "{out}")}};
    SF_Config c = {.tasks = t, .count = 3, .state = "db", .roots = SF_ARGS("src")};
    SF_Request r = {.jobs = 2, .targets = SF_ARGS("out/copy"), .mode = SF_PLAN, .cache = true};
    SF_Report rep = sf_build(&c, r);
    assert(rep.result == SF_PENDING && rep.pending == 2 && !present("db") && !present("out"));
    r.mode = SF_BUILD;
    rep = sf_build(&c, r);
    assert(rep.result == SF_EXECUTED && rep.started == 2 && !present("out/other"));
    text("out/copy", "A\nB\n");
    r.targets = NULL;
    rep = sf_build(&c, r);
    assert(rep.started == 1 && rep.reused == 2);
    rep = sf_build(&c, r);
    assert(rep.result == SF_REUSED && rep.reused == 3);
    put("src/input", "A\nB\n");
    rep = sf_build(&c, r);
    assert(rep.started == 2 && rep.reused == 1);
    assert(!remove("out/sorted"));
    rep = sf_build(&c, r);
    assert(rep.restored == 1 && rep.started == 0 && rep.reused == 2);
    put("src/input", "C\n");
    Trace tr = {.mutate = true};
    r.observer = (SF_Observer){trace, &tr};
    rep = sf_build(&c, r);
    assert(rep.result == SF_ERROR && rep.commits == 0 && tr.starts == tr.finished && tr.peak == 2);
    text("out/copy", "A\nB\n");
    text("out/sorted", "A\nB\n");
    tr = (Trace){0};
    r.cancelled = stop;
    r.user = &tr;
    rep = sf_build(&c, r);
    assert(rep.result == SF_ERROR && tr.starts == 1 && tr.finished == 1 && !rep.commits);
    r = (SF_Request){.mode = SF_CLEAN};
    assert(sf_build(&c, r).result == SF_EXECUTED);
    assert(!present("out/copy") && !present("out/sorted") && !present("out/other"));
    SF_Task cycle[] = {
        {.output = "one", .inputs = SF_ARGS("two"), .argv = SF_ARGS("cp", "two", "{out}")},
        {.output = "two", .inputs = SF_ARGS("one"), .argv = SF_ARGS("cp", "one", "{out}")}};
    r = (SF_Request){0};
    c.tasks = cycle;
    c.count = 2;
    assert(sf_build(&c, r).result == SF_ERROR);
    cycle[1].output = "one";
    assert(sf_build(&c, r).result == SF_ERROR);
    cycle[1].output = "one/two";
    assert(sf_build(&c, r).result == SF_ERROR);

    /* Failure blocks consumers but leaves independent branches eligible. */
    c.tasks = t;
    c.count = 3;
    t[1].argv = SF_ARGS("false", "{out}");
    r.keep_going = true;
    r.jobs = 1;
    rep = sf_build(&c, r);
    assert(rep.result == SF_ERROR && rep.started == 2 && !rep.commits && rep.failed == 1);
    assert(!present("out/other") && !present("out/copy"));
    t[1].argv = args;
    /* Retired directories retain their type. Additional user data must block clean. */
    SF_Task tree[] = {{.output = "gen",
                       .inputs = SF_ARGS("src/input"),
                       .argv = SF_ARGS("cp", "-R", "src", "{out}"),
                       .policy = {.publication = SF_TREE}},
                      t[2]};
    c.tasks = tree;
    c.count = 2;
    assert(sf_build(&c, r).result == SF_EXECUTED);
    assert(sf_build(&c, r).result == SF_REUSED);
    c.tasks = tree + 1;
    c.count = 1;
    put("src/input", "new\n");
    assert(sf_build(&c, r).result == SF_EXECUTED);
    assert(sf_build(&c, r).result == SF_REUSED);
    put("gen/unowned", "do not delete");
    r.mode = SF_CLEAN;
    assert(sf_build(&c, r).result == SF_ERROR);
    assert(present("gen/unowned") && present("out/other"));
    assert(!remove("gen/unowned"));
    assert(sf_build(&c, r).result == SF_EXECUTED);
    assert(!present("gen") && !present("out/other"));

    /* Fake transport runs only on this host. A missing ACK fences the state. */
    put("fake-ssh", "#!/bin/sh\nfor last do :; done\nexec /bin/sh -c \"$last\"\n");
    assert(!chmod("fake-ssh", 0755));
    tree[1].output = "out/with ' quote";
    tree[1].policy.execution = (SF_Exec){"test", "local-v1", "./fake-ssh"};
    r.mode = SF_BUILD;
    assert(sf_build(&c, r).result == SF_EXECUTED);
    text(tree[1].output, "new\n");
    put("fake-ssh", "#!/bin/sh\nexit 255\n");
    put("src/input", "newer\n");
    assert(sf_build(&c, r).result == SF_ERROR);
    text(tree[1].output, "new\n");
    r.mode = SF_CLEAN;
    assert(sf_build(&c, r).result == SF_ERROR);
    puts("API: demand, early cutoff, repair, E1, cancellation, graph, keep-going, trees, fake SSH "
         "OK");
}
