/* Shared cache integration on Linux. The parent directory is a disposable
   sandbox. Each child has its own outputs, lock, history and source files. */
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
static void check(const char *p, const char *s) {
    char buf[256] = {0};
    FILE *f = fopen(p, "rb");
    assert(f && fread(buf, 1, sizeof buf - 1, f) == strlen(s) && !strcmp(s, buf) && !fclose(f));
}
static bool exists(const char *p) {
    return !access(p, F_OK);
}
static void enter(const char *name) {
    assert(sf_mkdirs(name) && sf_chdir(name));
    put("in", "payload");
}
static void leave(void) {
    assert(sf_chdir(".."));
}
static void expect(SF_Report r, size_t launched, size_t hits, size_t stores) {
    if (r.result != SF_EXECUTED || r.started != launched || r.shared_hits != hits ||
        r.shared_stores != stores)
        fprintf(stderr, "result %d starts/hits/stores %zu/%zu/%zu, expected %zu/%zu/%zu\n",
                r.result, r.started, r.shared_hits, r.shared_stores, launched, hits, stores);
    assert(r.result == SF_EXECUTED && r.started == launched && r.shared_hits == hits);
    assert(r.restored >= hits && r.shared_stores == stores && r.commits == !!(launched || hits) && !r.failed);
}
typedef struct {
    bool change, pending;
    unsigned warnings;
} Events;
static void observe(void *arg, const SF_Event *e) {
    Events *events = arg;
    if (e->kind == SF_EV_WARNING)
        events->warnings++;
    if (e->kind == SF_EV_RESTORE && events->change) {
        put("in", "changed after import");
        events->change = false;
    }
    if (e->kind == SF_EV_START && events->pending) {
        assert(!exists("out/first") && !exists("out/second"));
        events->pending = false;
    }
}
static void groups(const char *cache) {
    SF_Output pair[] = {{"out/first", SF_FILE}, {"out/second", SF_PROGRAM}};
    SF_Projection content[] = {SF_CONTENT};
    SF_Task tasks[] = {
        {.output = "out/third",
         .inputs = SF_ARGS("out/first", "out/second"),
         .argv = SF_ARGS("sh", "-ec", "cat out/first out/second >\"$1\"", "join", "{out}")},
        {.outputs = pair,
         .output_count = 2,
         .inputs = SF_ARGS("in"),
         .projections = content,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec",
                         "cat in >\"$1\"; printf '#!/bin/sh\\nexit 0\\n' >\"$2\"; chmod 751 \"$2\"",
                         "gen", "{out}", "{out:1}")},
        {.output = "out/fourth",
         .inputs = SF_ARGS("in"),
         .projections = content,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "cat in >\"$1\"; chmod 700 \"$1\"", "dup", "{out}")}};
    SF_Config c = {.state = "db", .tasks = tasks, .count = 3, .environment = SF_ARGS("PATH")};
    Events events = {0};
    SF_Request r = {
        .shared = {.directory = cache, .scope = "v1"}, .jobs = 3, .observer = {observe, &events}};
    enter("producer");
    r.mode = SF_PLAN;
    assert(sf_build(&c, r).pending == 3 && !exists(cache));
    r.mode = SF_BUILD;
    expect(sf_build(&c, r), 3, 0, 3);
    assert(!events.warnings);
    leave();
    /* All four outputs include only three byte sequences. */
    char *cas = sf_path_join(cache, "sf3-v1/cas");
    SF_Paths blobs = {0};
    assert(sf_sources(cas, NULL, false, &blobs) && blobs.n == 3);
    char *script = NULL;
    for (size_t i = 0; i < blobs.n; i++) {
        FILE *f = fopen(blobs.v[i], "rb");
        assert(f);
        if (fgetc(f) == '#')
            script = blobs.v[i];
        assert(!fclose(f));
    }
    assert(script);
    enter("consumer");
    assert(!chmod("in", 0600));
    r.shared.read_only = true;
    r.targets = SF_ARGS("out/second");
    expect(sf_build(&c, r), 0, 1, 0);
    assert(!exists("out/third") && !exists("out/fourth"));
    check("out/first", "payload");
    assert(!system("./out/second"));
    r.targets = NULL;
    expect(sf_build(&c, r), 0, 2, 0);
    struct stat a, b;
    assert(!stat("out/first", &a) && !stat("out/fourth", &b));
    assert((a.st_mode & 0777) != (b.st_mode & 0777) && (b.st_mode & 0777) == 0700);
    assert(sf_build(&c, r).reused == 3);
    put("out/second", "damaged");
    expect(sf_build(&c, r), 0, 1, 0);
    assert(!stat("out/first", &b) && a.st_ino == b.st_ino);
    assert(!system("./out/second"));
    /* The optional local cache wins when both layers have the same result. */
    r.cache = true;
    assert(!remove("out/second"));
    expect(sf_build(&c, r), 0, 1, 0);
    assert(!remove("out/second"));
    SF_Report local = sf_build(&c, r);
    expect(local, 0, 0, 0);
    assert(local.restored == 1 && !local.shared_misses);
    r.cache = false;
    leave();
    enter("foreign");
    assert(sf_mkdirs("out"));
    put("out/second", "unowned");
    assert(sf_build(&c, r).result == SF_ERROR && !exists("out/first"));
    check("out/second", "unowned");
    leave();
    enter("unstable");
    r.targets = SF_ARGS("out/second");
    events.change = true;
    SF_Report unstable = sf_build(&c, r);
    assert(unstable.result == SF_ERROR && !unstable.commits && !events.change);
    assert(!exists("out/first") && !exists("out/second") && !exists("db/history.sf3"));
    leave();
    enter("downstream");
    r.targets = SF_ARGS("out/third");
    const char *const *join = tasks[0].argv;
    tasks[0].argv = SF_ARGS("false", "{out}");
    SF_Report failed = sf_build(&c, r);
    assert(failed.result == SF_ERROR && failed.shared_hits == 1 && !failed.commits);
    assert(!exists("out/first") && !exists("out/second"));
    tasks[0].argv = join;
    leave();
    enter("partial");
    events.pending = true;
    r.shared.read_only = false;
    r.targets = SF_ARGS("out/second");
    assert(!remove(script));
    expect(sf_build(&c, r), 1, 0, 1);
    assert(!events.pending && events.warnings && exists(script));
    leave();
    enter("broken");
    events.pending = true;
    put(script, "bad");
    expect(sf_build(&c, r), 1, 0, 1);
    assert(!events.pending);
    leave();
    enter("repaired");
    expect(sf_build(&c, r), 0, 1, 0);
    assert(!system("./out/second"));
    leave();
    sf_paths_free(&blobs);
    free(cas);
    puts("Shared API: multiple products, CAS dedup, permissions, partial repair, E1, failure "
         "rollback OK");
}
static void policies(const char *store) {
    SF_Projection proj[] = {SF_STAMP};
    SF_Task t = {.output = "o",
                 .inputs = SF_ARGS("in"),
                 .projections = proj,
                 .projection_count = 1,
                 .argv = SF_ARGS("cp", "in", "{out}")};
    SF_Config c = {.state = "db", .tasks = &t, .count = 1, .environment = SF_ARGS("PATH")};
    SF_Request r = {.shared = {.directory = store, .scope = "skip"}};
    enter("policies");
    SF_Report report = sf_build(&c, r);
    expect(report, 1, 0, 0);
    assert(report.shared_skipped == 1 && !exists(store));
    r.mode = SF_CLEAN;
    assert(sf_build(&c, r).result == SF_EXECUTED);
    proj[0] = SF_CONTENT;
    r.mode = SF_BUILD;
    r.shared.read_only = true;
    expect(sf_build(&c, r), 1, 0, 0);
    assert(!exists(store));
    r.shared.read_only = false;
    r.mode = SF_VERIFY;
    t.argv = SF_ARGS("sh", "-ec", "echo $$ >\"$1\"", "vary", "{out}");
    assert(sf_build(&c, r).result == SF_ERROR && !exists(store));
    check("o", "payload");
    r.mode = SF_BUILD;
    t.argv = SF_ARGS("cp", "in", "{out}");
    r.shared.scope = NULL;
    assert(sf_build(&c, r).result == SF_ERROR);
    r.shared.scope = "toolchain-1";
    char *cwd = sf_cwd();
    r.shared.directory = cwd;
    assert(sf_build(&c, r).result == SF_ERROR);
    free(cwd);
    r.shared.directory = store;
    t.policy.toolchain.identity = "A";
    expect(sf_build(&c, r), 1, 0, 1);
    t.policy.toolchain.identity = "B";
    expect(sf_build(&c, r), 1, 0, 1);
    t.policy.toolchain.identity = "A";
    expect(sf_build(&c, r), 0, 1, 0);
    leave();
    puts("Shared policies: scope, readonly, metadata exclusion, toolchain identity, failed verify "
         "OK");
}
static void trees(const char *cache) {
    SF_Output outputs[] = {{"published/note", SF_FILE}, {"published/pkg", SF_TREE}};
    SF_Task t = {
        .outputs = outputs,
        .output_count = 2,
        .inputs = SF_ARGS("in"),
        .argv =
            SF_ARGS("sh", "-ec",
                    "cat in >\"$1\"; mkdir -p \"$2/lib/empty\"; chmod 750 \"$2/lib\"; "
                    "cat in >\"$2/lib/copy\"; printf 'hello' >\"$2/start\"; chmod 711 \"$2/start\"",
                    "gen", "{out}", "{out:1}")};
    SF_Config c = {.state = "db", .tasks = &t, .count = 1, .environment = SF_ARGS("PATH")};
    SF_Request r = {.shared = {.directory = cache, .scope = "pkg"},
                    .targets = SF_ARGS("published/pkg")};
    enter("tree-origin");
    expect(sf_build(&c, r), 1, 0, 1);
    leave();
    char *objects = sf_path_join(cache, "sf3-v1/cas"), *trees = sf_path_join(cache, "sf3-v1/trees");
    SF_Paths blobs = {0}, indexes = {0};
    assert(sf_sources(objects, NULL, false, &blobs) && blobs.n == 2);
    assert(sf_sources(trees, NULL, false, &indexes) && indexes.n == 1);
    struct stat before, after;
    assert(!stat(indexes.v[0], &before));
    enter("tree-republish");
    r.mode = SF_REBUILD;
    expect(sf_build(&c, r), 1, 0, 1);
    r.mode = SF_BUILD;
    assert(!stat(indexes.v[0], &after) && after.st_ino == before.st_ino);
    leave();
    enter("tree-consumer");
    expect(sf_build(&c, r), 0, 1, 0);
    check("published/note", "payload");
    check("published/pkg/lib/copy", "payload");
    check("published/pkg/start", "hello");
    assert(exists("published/pkg/lib/empty"));
    struct stat st;
    assert(!stat("published/pkg/lib", &st) && (st.st_mode & 0777) == 0750);
    assert(!stat("published/pkg/start", &st) && (st.st_mode & 0777) == 0711);
    assert(sf_build(&c, r).reused == 1);
    put("published/pkg/lib/copy", "bad leaf");
    expect(sf_build(&c, r), 0, 1, 0);
    check("published/pkg/lib/copy", "payload");
    leave();
    enter("tree-broken");
    for (size_t j = 0; j < blobs.n; j++) {
        assert(!stat(blobs.v[j], &st));
        if (st.st_size == 5)
            assert(!remove(blobs.v[j]));
    }
    expect(sf_build(&c, r), 1, 0, 1);
    check("published/pkg/start", "hello");
    leave();
    enter("tree-corrupt");
    put(indexes.v[0], "not a tree");
    expect(sf_build(&c, r), 1, 0, 1);
    r.targets = NULL;
    r.mode = SF_CLEAN;
    assert(sf_build(&c, r).result == SF_EXECUTED && !exists("published/pkg"));
    leave();
    sf_paths_free(&blobs);
    sf_paths_free(&indexes);
    free(objects);
    free(trees);
    puts("Shared trees: empty dirs, typed siblings, modes, leaf dedup, missing bytes and invalid "
         "tree index OK");
}

/* Intentionally violate the explicit-input contract under forced builds.
   A later cold build must not consume either mutually inconsistent result. */
static void disagreement(const char *cache) {
    SF_Task task = {.output = "result", .argv = SF_ARGS("cp", "hidden", "{out}")};
    SF_Config cfg = {.tasks = &task, .count = 1, .state = "db", .environment = SF_ARGS("PATH")};
    Events events = {0};
    SF_Request r = {.shared = {.directory = cache, .scope = "bad-recipe"},
                    .observer = {observe, &events}};
    enter("conflict-one");
    put("hidden", "first");
    expect(sf_build(&cfg, r), 1, 0, 1);
    leave();
    enter("conflict-two");
    r.mode = SF_REBUILD;
    put("hidden", "second");
    expect(sf_build(&cfg, r), 1, 0, 0);
    check("result", "second");
    assert(events.warnings);
    leave();
    enter("conflict-three");
    r.mode = SF_BUILD;
    r.shared.read_only = true;
    events.warnings = 0;
    put("hidden", "third");
    expect(sf_build(&cfg, r), 1, 0, 0);
    check("result", "third");
    assert(events.warnings);
    leave();
    enter("conflict-four");
    r.mode = SF_BUILD;
    r.shared.read_only = false;
    events.warnings = 0;
    put("hidden", "fourth");
    expect(sf_build(&cfg, r), 1, 0, 0);
    check("result", "fourth");
    assert(events.warnings);
    leave();
    puts("Shared conflict: inconsistent forced results quarantined before a third cold build and "
         "a later publication stays blocked OK");
}
int main(void) {
    char *dir = sf_cwd();
    char *cache = sf_path_join(dir, "shared");
    char *other = sf_path_join(dir, "other");
    char *tree = sf_path_join(dir, "trees");
    trees(tree);
    free(tree);
    groups(cache);
    disagreement(cache);
    policies(other);
    free(other);
    free(cache);
    free(dir);
    return 0;
}
