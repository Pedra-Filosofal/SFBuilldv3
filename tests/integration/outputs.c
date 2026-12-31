/* Linux integration tests. Run in a disposable directory via tests/run.py. */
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
    return !access(p, F_OK);
}
static void check(const char *p, const char *s) {
    char data[256] = {0};
    FILE *f = fopen(p, "rb");
    assert(f && fread(data, 1, sizeof data - 1, f) == strlen(s) && !strcmp(data, s));
    assert(!fclose(f));
}
static void expect(SF_Report r, size_t starts, size_t reuses, size_t restores) {
    if (r.result == SF_ERROR || r.started != starts || r.reused != reuses || r.restored != restores)
        fprintf(stderr,
                "got result=%d, %zu starts, %zu reuses, %zu repairs; expected %zu/%zu/%zu\n",
                r.result, r.started, r.reused, r.restored, starts, reuses, restores);
    assert(r.result == ((starts || restores) ? SF_EXECUTED : SF_REUSED));
    assert(r.started == starts && r.reused == reuses && r.restored == restores && !r.failed);
    assert(r.commits == (starts != 0));
}
typedef struct {
    size_t products, affected, discovered, blocked;
    bool saw_second, change;
} Trace;
static void observe(void *user, const SF_Event *e) {
    Trace *t = user;
    if (e->kind == SF_EV_PRODUCT) {
        t->products++;
        if (!strcmp(e->path, "gen/b"))
            t->saw_second = true;
    }
    if (e->kind == SF_EV_DISCOVERED)
        t->discovered++;
    if (e->kind == SF_EV_AFFECTED)
        t->affected++;
    if (e->kind == SF_EV_PLAN && !strcmp(e->message, sf_reason(SF_BLOCKED)))
        t->blocked++;
    if (t->change && e->kind == SF_EV_FINISH) {
        put("gen/b", "changed after execution");
        t->change = false;
    }
}
static void rejects(SF_Config *c) {
    SF_Report r = sf_build(c, (SF_Request){.mode = SF_PLAN});
    assert(r.result == SF_ERROR && !r.started && !r.commits);
}
static void multiple(void) {
    put("a.in", "left");
    put("b.in", "right");
    SF_Output products[] = {{"gen/a", SF_FILE}, {"gen/b", SF_FILE}};
    const char *const *cmd = SF_ARGS(
        "sh", "-ec", "cat a.in >\"$2\"; cat b.in >\"$1\"; printf 'sf: a.in b.in\\n' >\"$3\"", "gen",
        "{out:1}", "{out:0}", "{dep}");
    SF_Task tasks[] = {
        {.output = "copy/b", .inputs = SF_ARGS("gen/b"), .argv = SF_ARGS("cp", "gen/b", "{out}")},
        {.outputs = products, .output_count = 2, .argv = cmd, .policy = {.discovery = SF_DEP_GNU}},
        {.output = "copy/a", .inputs = SF_ARGS("gen/a"), .argv = SF_ARGS("cp", "gen/a", "{out}")},
        {.output = "copy/ab",
         .inputs = SF_ARGS("gen/a", "gen/b"),
         .argv = SF_ARGS("sh", "-ec", "cat gen/a gen/b >\"$1\"", "gen", "{out}")}};
    SF_Config c = {.state = "multi", .tasks = tasks, .count = 4};
    Trace trace = {0};
    SF_Request r = {.jobs = 4, .cache = true, .observer = {observe, &trace}, .mode = SF_PLAN};
    SF_Report q = sf_build(&c, r);
    assert(q.result == SF_PENDING && q.pending == 4 && trace.blocked == 3);
    assert(!exists("gen") && !exists("multi"));
    r.targets = SF_ARGS("gen/b");
    r.mode = SF_BUILD;
    assert(sf_mkdirs("gen"));
    put("gen/b", "foreign");
    assert(sf_build(&c, r).result == SF_ERROR && !exists("gen/a"));
    check("gen/b", "foreign");
    assert(!remove("gen/b"));
    expect(sf_build(&c, r), 1, 0, 0);
    check("gen/a", "left");
    check("gen/b", "right");
    assert(!exists("copy"));
    r.targets = NULL;
    expect(sf_build(&c, r), 3, 1, 0);
    expect(sf_build(&c, r), 0, 4, 0);
    put("b.in", "RIGHT");
    expect(sf_build(&c, r), 3, 1, 0);
    check("copy/b", "RIGHT");
    check("copy/ab", "leftRIGHT");
    r.mode = SF_GRAPH;
    assert(sf_build(&c, r).result == SF_REUSED);
    assert(trace.products == 5 && trace.discovered == 2 && trace.saw_second);
    r.mode = SF_CONSUMERS;
    r.query = "gen/b";
    assert(sf_build(&c, r).result == SF_REUSED && trace.affected == 2);
    trace.affected = 0;
    r.mode = SF_IMPACT;
    r.query = "b.in";
    assert(sf_build(&c, r).result == SF_REUSED && trace.affected == 5);
    r.mode = SF_BUILD;
    struct stat old, now;
    assert(!stat("gen/a", &old));
    put("gen/b", "bad");
    expect(sf_build(&c, r), 0, 3, 1);
    check("gen/b", "RIGHT");
    assert(!stat("gen/a", &now) && old.st_ino == now.st_ino);
    /* Leave one correct cache entry and drop the other. A partial restore
       must not survive into the fresh invocation. */
    assert(!system(
        "for f in multi/objects/*; do if [ \"$(cat \"$f\")\" = RIGHT ]; then rm \"$f\"; fi; done"));
    assert(!remove("gen/a") && !remove("gen/b"));
    expect(sf_build(&c, r), 1, 3, 0);
    check("gen/a", "left");
    check("gen/b", "RIGHT");
    assert(!remove("gen/a") && !remove("gen/b"));
    expect(sf_build(&c, r), 0, 3, 1);
    /* A downstream failure must roll back both outputs and any completed peers. */
    const char *const *copy = tasks[0].argv;
    tasks[0].argv = SF_ARGS("sh", "-c", "exit 9", "failed", "{out}");
    put("a.in", "new A");
    put("b.in", "new B");
    r.keep_going = true;
    q = sf_build(&c, r);
    assert(q.result == SF_ERROR && q.started == 4 && q.failed == 1 && !q.commits);
    check("gen/a", "left");
    check("gen/b", "RIGHT");
    check("copy/ab", "leftRIGHT");
    check("copy/a", "left");
    tasks[0].argv = copy;
    r.keep_going = false;
    r.targets = SF_ARGS("gen/b");
    tasks[1].argv = SF_ARGS("sh", "-ec", "echo bad >\"$1\"; echo 'sf: a.in' >\"$3\"", "incomplete",
                            "{out}", "{out:1}", "{dep}");
    assert(sf_build(&c, r).result == SF_ERROR);
    check("gen/a", "left");
    check("gen/b", "RIGHT");
    tasks[1].argv = cmd;
    trace.change = true;
    assert(sf_build(&c, r).result == SF_ERROR && !trace.change);
    check("gen/a", "left");
    check("gen/b", "RIGHT");
    tasks[1].argv =
        SF_ARGS("sh", "-ec", "echo stable >\"$1\"; echo $$ >\"$2\"; echo 'sf: a.in' >\"$3\"",
                "different", "{out}", "{out:1}", "{dep}");
    r.mode = SF_VERIFY;
    q = sf_build(&c, r);
    assert(q.result == SF_ERROR && q.started == 2 && !q.commits);
    check("gen/a", "left");
    check("gen/b", "RIGHT");
    tasks[1].argv = cmd;
    r.targets = NULL;
    expect(sf_build(&c, r), 8, 0, 0);
    r.mode = SF_BUILD;
    expect(sf_build(&c, r), 0, 4, 0);
    check("copy/ab", "new Anew B");
    products[1].path = "gen/a";
    rejects(&c);
    products[1].path = "gen/a/nested";
    rejects(&c);
    products[1].path = "gen/b";
    tasks[1].inputs = SF_ARGS("copy/b");
    rejects(&c);
    tasks[1].inputs = NULL;
    tasks[1].output = "also";
    rejects(&c);
    tasks[1].output = NULL;
    const char *bad[] = {
        "{out}",  "{out:0}", "{out:2}", "{out:-1}", "{out:01}", "{out:}", "{out:9999999999999}",
        "literal"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        tasks[1].argv = SF_ARGS("true", "{out}", bad[i], "{dep}");
        rejects(&c);
    }
    tasks[1].argv = cmd;
    r.mode = SF_CLEAN;
    put("gen/b", "user changes");
    assert(sf_build(&c, r).result == SF_ERROR && exists("gen/a") && exists("copy/a"));
    put("gen/b", "new B");
    assert(sf_build(&c, r).result == SF_EXECUTED && !exists("gen/b") && !exists("gen/a"));
    puts("Multiple outputs: selection, CSR, depfile, cutoff, graph, repair, E1, rollback, verify "
         "and clean OK");
}
static void mixed(void) {
    SF_Output products[] = {{"mixed/bin", SF_PROGRAM}, {"mixed/tree", SF_TREE}};
    SF_Task tasks[] = {
        {.outputs = products,
         .output_count = 2,
         .argv = SF_ARGS("sh", "-ec",
                         "echo hello >\"$1\"; chmod +x \"$1\"; mkdir \"$2\"; echo t >\"$2/a\"",
                         "go", "{out}", "{out:1}")},
        {.output = "mixed/text",
         .inputs = SF_ARGS("mixed/tree"),
         .argv = SF_ARGS("cp", "mixed/tree/a", "{out}")}};
    SF_Config c = {.state = "mixed-db", .tasks = tasks, .count = 2};
    SF_Request r = {.cache = true};
    expect(sf_build(&c, r), 2, 0, 0);
    assert(!access("mixed/bin", X_OK));
    assert(!remove("mixed/bin"));
    expect(sf_build(&c, r), 0, 1, 1);
    assert(!access("mixed/bin", X_OK));
    put("mixed/tree/a", "changed");
    expect(sf_build(&c, r), 1, 1, 0);
    check("mixed/text", "t\n");
    tasks[0].argv =
        SF_ARGS("sh", "-ec", "echo bad >\"$1\"; mkdir \"$2\"", "fail", "{out}", "{out:1}");
    assert(sf_build(&c, r).result == SF_ERROR);
    check("mixed/bin", "hello\n");
    check("mixed/tree/a", "t\n");
    assert(sf_build(&c, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    puts("Mixed outputs: executable mode, tree, selective repair and invalid stage OK");
}
static void projections(void) {
    SF_Projection exists_only[] = {SF_EXISTS}, stamp[] = {SF_STAMP}, content[] = {SF_CONTENT};
    SF_Task tasks[] = {
        {.output = "proj/has",
         .inputs = SF_ARGS("optional"),
         .projections = exists_only,
         .projection_count = 1,
         .argv =
             SF_ARGS("sh", "-ec", "if test -f optional; then echo yes; else echo no; fi >\"$1\"",
                     "go", "{out}")},
        {.output = "proj/stamp",
         .inputs = SF_ARGS("data"),
         .projections = stamp,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "wc -c <data >\"$1\"", "go", "{out}")},
        {.output = "proj/content",
         .inputs = SF_ARGS("data"),
         .projections = content,
         .projection_count = 1,
         .policy = {.discovery = SF_DEP_GNU},
         .argv = SF_ARGS("sh", "-ec", "cat data >\"$1\"; echo 'sf: data' >\"$2\"", "go", "{out}",
                         "{dep}")},
        {.output = "proj/default",
         .inputs = SF_ARGS("data"),
         .argv = SF_ARGS("cp", "data", "{out}")}};
    SF_Config c = {.state = "proj-db", .tasks = tasks, .count = 4};
    SF_Request r = {.jobs = 3};
    put("data", "one");
    assert(!chmod("data", 0644));
    expect(sf_build(&c, r), 4, 0, 0);
    check("proj/has", "no\n");
    expect(sf_build(&c, r), 0, 4, 0);
    put("optional", "yes");
    expect(sf_build(&c, r), 1, 3, 0);
    check("proj/has", "yes\n");
    put("optional", "totally different");
    expect(sf_build(&c, r), 0, 4, 0);
    assert(!remove("optional"));
    expect(sf_build(&c, r), 1, 3, 0);
    check("proj/has", "no\n");
    struct timespec times[2] = {{1000000000, 0}, {1000000000, 0}};
    assert(!utimensat(AT_FDCWD, "data", times, 0));
    expect(sf_build(&c, r), 1, 3, 0);
    assert(!chmod("data", 0600));
    expect(sf_build(&c, r), 2, 2, 0);
    put("data", "bytes");
    expect(sf_build(&c, r), 3, 1, 0);
    check("proj/content", "bytes");
    expect(sf_build(&c, r), 0, 4, 0);
    content[0] = SF_DEFAULT;
    expect(sf_build(&c, r), 1, 3, 0);
    content[0] = (SF_Projection)99;
    rejects(&c);
    content[0] = SF_CONTENT;
    tasks[2].projection_count = 0;
    rejects(&c);
    tasks[2].projection_count = 1;
    tasks[2].projections = NULL;
    rejects(&c);
    tasks[2].projections = content;
    tasks[0].projections = content;
    assert(sf_build(&c, r).result == SF_ERROR);
    tasks[0].projections = exists_only;
    assert(sf_build(&c, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    /* One producer rewrite, identical payload, newly installed metadata. */
    put("seed", "abc");
    SF_Task generated[] = {
        {.output = "parts/in",
         .inputs = SF_ARGS("seed"),
         .argv = SF_ARGS("sh", "-ec", "printf x >\"$1\"", "x", "{out}")},
        {.output = "parts/s",
         .inputs = SF_ARGS("parts/in"),
         .projections = stamp,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "wc -c <parts/in >\"$1\"", "go", "{out}")},
        {.output = "parts/c",
         .inputs = SF_ARGS("parts/in"),
         .projections = content,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "cat parts/in >\"$1\"", "go", "{out}")},
        {.output = "parts/e",
         .inputs = SF_ARGS("parts/in"),
         .projections = exists_only,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "test -e parts/in && echo yes >\"$1\"", "go", "{out}")}};
    c.tasks = generated;
    r.cache = true;
    expect(sf_build(&c, r), 4, 0, 0);
    put("seed", "changed");
    expect(sf_build(&c, r), 2, 2, 0);
    assert(!remove("parts/in"));
    expect(sf_build(&c, r), 1, 2, 1);
    expect(sf_build(&c, (SF_Request){.mode = SF_VERIFY, .jobs = 3}), 8, 0, 0);
    expect(sf_build(&c, r), 0, 4, 0);
    assert(sf_build(&c, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    puts("Projections: existence, metadata, content, mode, explicit depfile input, generated "
         "inputs and verify OK");
}
static SF_Result visit(const SF_Config *cfg, void *user) {
    size_t *n = user;
    *n = cfg->count;
    assert(cfg->count == 7 && cfg->tasks[0].output_count == 2);
    assert(!strcmp(cfg->tasks[1].inputs[0], "src/main.c"));
    assert(!strcmp(cfg->tasks[2].inputs[1], "bin/a.a"));
    assert(!strcmp(cfg->tasks[2].inputs[2], "bin/b.so"));
    assert(!strcmp(cfg->tasks[4].argv[0], "ar"));
    assert(!strcmp(cfg->tasks[5].argv[1], "-fPIC"));
    assert(!strcmp(cfg->tasks[6].argv[1], "-shared"));
    return SF_REUSED;
}
static void run_native(const char *value) {
    assert(!system("./bin/app > result"));
    check("result", value);
}
static void native(void) {
    assert(sf_mkdirs("src") && sf_mkdirs("inc"));
    put("src/main.c", "#include <stdio.h>\nint a(void); int b(void);\n"
                      "int main(void) { printf(\"%d\\n\",a()+b()); return 0; }\n");
    put("inc/value.h", "#define VALUE 20\n");
    put("src/b.c", "#include <value.h>\nint b(void){return VALUE+EXTRA;}\n");
    put("src/count", "10");
    SF_Output generated[] = {{"generated/a.c", SF_FILE}, {"generated/a.h", SF_FILE}};
    SF_Task custom = {.outputs = generated,
                      .output_count = 2,
                      .inputs = SF_ARGS("src/count"),
                      .argv = SF_ARGS("sh", "-ec",
                                      "echo 'int a(void){return BASE+OFFSET;}' >\"$1\"; echo "
                                      "\"#define BASE $(cat src/count)\" >\"$2\"",
                                      "go", "{out}", "{out:1}")};
    SF_Unit main_unit = {.source = "src/main.c", .object = "obj/main.o"};
    SF_Unit a = {.source = "generated/a.c",
                 .object = "obj/a.o",
                 .inputs = SF_ARGS("generated/a.h"),
                 .flags = SF_ARGS("-include", "generated/a.h", "-DOFFSET=2")};
    SF_Unit b = {.source = "src/b.c", .object = "obj/b.o", .flags = SF_ARGS("-Iinc")};
    SF_NativeTarget targets[] = {{.kind = SF_EXECUTABLE,
                                  .output = "bin/app",
                                  .units = &main_unit,
                                  .unit_count = 1,
                                  .cc = "gcc",
                                  .linker = "gcc",
                                  .libraries = SF_ARGS("bin/a.a", "bin/b.so"),
                                  .link_flags = SF_ARGS("-Wl,--as-needed")},
                                 {.kind = SF_ARCHIVE,
                                  .output = "bin/a.a",
                                  .units = &a,
                                  .unit_count = 1,
                                  .cc = "gcc",
                                  .archiver = "ar"},
                                 {.kind = SF_SHARED_LIBRARY,
                                  .output = "bin/b.so",
                                  .units = &b,
                                  .unit_count = 1,
                                  .cc = "gcc",
                                  .flags = SF_ARGS("-DEXTRA=10")}};
    SF_Native pr = {.state = "native-db",
                    .targets = targets,
                    .count = 3,
                    .tasks = &custom,
                    .task_count = 1,
                    .roots = SF_ARGS("src"),
                    .includes = SF_ARGS("inc")};
    size_t n = 0;
    assert(sf_native_visit(&pr, visit, &n) == SF_REUSED && n == 7 && !exists("native-db"));
    SF_Request r = {.mode = SF_PLAN, .jobs = 4, .targets = SF_ARGS("bin/a.a"), .cache = true};
    SF_Report plan = sf_native_build(&pr, r);
    assert(plan.result == SF_PENDING && plan.pending == 3 && !exists("native-db"));
    r.mode = SF_BUILD;
    expect(sf_native_build(&pr, r), 3, 0, 0);
    assert(!exists("bin/app") && !exists("obj/b.o"));
    r.targets = SF_ARGS("bin/app");
    expect(sf_native_build(&pr, r), 4, 3, 0);
    run_native("42\n");
    expect(sf_native_build(&pr, r), 0, 7, 0);
    put("src/count", "11");
    expect(sf_native_build(&pr, r), 4, 3, 0);
    run_native("43\n");
    put("inc/value.h", "#define VALUE 21\n");
    expect(sf_native_build(&pr, r), 3, 4, 0);
    run_native("44\n");
    b.flags = SF_ARGS("-Iinc", "-DEXTRA2=1");
    expect(sf_native_build(&pr, r), 1, 6, 0);
    assert(!remove("bin/a.a"));
    expect(sf_native_build(&pr, r), 0, 6, 1);
    r.mode = SF_VERIFY;
    expect(sf_native_build(&pr, r), 14, 0, 0);
    r.mode = SF_BUILD;
    expect(sf_native_build(&pr, r), 0, 7, 0);
    targets[0].linker = "false";
    put("src/count", "12");
    SF_Report failed = sf_native_build(&pr, r);
    assert(failed.result == SF_ERROR && !failed.commits && failed.failed == 1);
    check("generated/a.h", "#define BASE 11\n");
    run_native("44\n");
    targets[0].linker = "gcc";
    targets[1].libraries = SF_ARGS("bin/b.so");
    assert(sf_native_build(&pr, r).result == SF_ERROR);
    targets[1].libraries = NULL;
    targets[1].unit_count = SIZE_MAX;
    assert(sf_native_build(&pr, r).result == SF_ERROR);
    targets[1].unit_count = 1;
    /* Dropping the generator would turn two owned products into source files. */
    pr.task_count = 0;
    assert(sf_native_build(&pr, (SF_Request){.mode = SF_CLEAN}).result == SF_ERROR);
    assert(exists("generated/a.c") && exists("generated/a.h") && exists("bin/app"));
    pr.task_count = 1;
    assert(sf_native_build(&pr, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    assert(!exists("generated/a.h") && !exists("bin/a.a") && !exists("bin/b.so") &&
           !exists("obj/main.o") && !exists("bin/app") && exists("src/main.c"));
    puts("Native: custom generator + generated C/header + ordered archive/shared link, incremental "
         "updates and rollback OK");
}
static void retired(void) {
    const char *const *inputs =
        SF_ARGS("p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8", "prior/a");
    for (size_t i = 0; i < 9; i++)
        put(inputs[i], "x");
    SF_Projection projections[10] = {SF_CONTENT};
    SF_Task tasks[] = {
        {.output = "prior/a", .argv = SF_ARGS("sh", "-ec", "echo a >\"$1\"", "gen", "{out}")},
        {.output = "prior/b",
         .inputs = inputs,
         .projections = projections,
         .projection_count = 10,
         .policy = {.discovery = SF_DEP_GNU},
         .argv = SF_ARGS("sh", "-ec", "cat prior/a >\"$1\"; echo 'sf: p0 prior/a' >\"$2\"", "use",
                         "{out}", "{dep}")}};
    SF_Config c = {.state = "prior-db", .tasks = tasks, .count = 2};
    SF_Request r = {.jobs = 2};
    expect(sf_build(&c, r), 2, 0, 0);
    assert(!chmod("p0", 0700));
    expect(sf_build(&c, r), 0, 2, 0);
    /* A retired product must not silently reappear as an external depfile input. */
    c.tasks++;
    c.count--;
    tasks[1].inputs = SF_ARGS("p0");
    tasks[1].projection_count = 1;
    SF_Report invalid = sf_build(&c, r);
    assert(invalid.result == SF_ERROR && !invalid.commits);
    tasks[1].argv =
        SF_ARGS("sh", "-ec", "cat p0 >\"$1\"; echo 'sf: p0' >\"$2\"", "valid", "{out}", "{dep}");
    expect(sf_build(&c, r), 1, 0, 0);
    check("prior/b", "x");
    assert(sf_build(&c, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    assert(!exists("prior/a") && !exists("prior/b"));
    puts("Ownership: retired outputs, depfile membership and cleanup preflight OK");
}

static void claims_guard(void) {
    assert(sf_mkdirs("claims") && sf_chdir("claims"));
    put("input", "data");
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS("sh", "-c", "cp input \"$1\"", "copy", "{out}")};
    SF_Config cfg = {.state = "db", .tasks = &task, .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Request request = {.jobs = 1};
    expect(sf_build(&cfg, request), 1, 0, 0);
    char *journal = sf_path_join("db", "inflight.sf3"), *tmp = NULL;
    FILE *f = sfz_stage(journal, &tmp);
    assert(f);
    sfz_Writer w = {.f = f, .h = sf_priv_hash_init(), .ok = true};
    sfz_write(&w, "SF3I\001\0\0\0", 8);
    sfz_write32(&w, 1);
    sfz_writepath(&w, "new");
    assert(sfz_publish(f, tmp, journal, sfz_writer_done(&w)));
    request.mode = SF_CLEAN;
    SF_Report report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR && exists("out"));
    f = sfz_stage(journal, &tmp);
    assert(f);
    w = (sfz_Writer){.f = f, .h = sf_priv_hash_init(), .ok = true};
    sfz_write(&w, "SF3I\001\0\0\0", 8);
    sfz_write32(&w, 1);
    sfz_writepath(&w, "out");
    assert(sfz_publish(f, tmp, journal, sfz_writer_done(&w)));
    free(journal);
    report = sf_build(&cfg, request);
    assert(report.result == SF_EXECUTED && !exists("out"));
    assert(sf_chdir(".."));
    puts("Claims: clean refuses a claimed product absent from history and accepts one in history "
         "OK");
}

int main(void) {
    retired();
    multiple();
    mixed();
    projections();
    native();
    claims_guard();
    return 0;
}
