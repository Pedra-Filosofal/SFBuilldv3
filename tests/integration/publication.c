/* Linux regression suite. Only this translation unit injects rename failures. */
#define _XOPEN_SOURCE 700
#include <stdio.h>
static int inject_rename(const char *, const char *);
#define rename inject_rename
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#undef rename
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
static const char *fail_dest, *error_path;
static int inject_rename(const char *src, const char *dst) {
    if (fail_dest && !strcmp(fail_dest, dst)) {
        fail_dest = NULL;
        errno = EIO;
        return -1;
    }
    return rename(src, dst);
}
static void put(const char *path, const char *value) {
    FILE *f = fopen(path, "wb");
    assert(f && fputs(value, f) >= 0 && !fclose(f));
}
static struct stat info(const char *path) {
    struct stat st;
    assert(!stat(path, &st));
    return st;
}
static void unchanged(const char *path, struct stat before) {
    struct stat after = info(path);
    assert(before.st_ino == after.st_ino && before.st_size == after.st_size);
    assert(before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
           before.st_mtim.tv_nsec == after.st_mtim.tv_nsec);
    assert(before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
           before.st_ctim.tv_nsec == after.st_ctim.tv_nsec);
}
static void expect_text(const char *p, const char *text) {
    FILE *f = fopen(p, "rb");
    char buf[50] = {0};
    assert(f && fread(buf, 1, sizeof buf - 1, f) == strlen(text) && !strcmp(buf, text) &&
           !fclose(f));
}
static void event(void *arg, const SF_Event *ev) {
    if (ev->kind == SF_EV_ERROR && ev->path && !strcmp(ev->path, error_path))
        *(bool *)arg = true;
}
static void rollback(void) {
    SF_Output outs[] = {{"first", SF_FILE}, {"second", SF_PROGRAM}, {"last", SF_TREE}};
    SF_Task t = {
        .outputs = outs,
        .output_count = 3,
        .inputs = SF_ARGS("in"),
        .argv =
            SF_ARGS("sh", "-ec",
                    "cp in \"$1\"; cp in \"$2\"; chmod 755 \"$2\"; mkdir \"$3\"; cp in \"$3/leaf\"",
                    "gen", "{out}", "{out:1}", "{out:2}")};
    SF_Config c = {.state = "rb", .tasks = &t, .count = 1};
    SF_Request r = {0};
    put("in", "old");
    assert(sf_build(&c, r).started == 1);
    struct stat checkpoint = info("rb/history.sf3");
    put("in", "new");
    for (size_t i = 0; i < 3; i++) {
        fail_dest = outs[i].path;
        const char *p = i == 2 ? "last/leaf" : fail_dest;
        struct stat before = info(p);
        SF_Report q = sf_build(&c, r);
        assert(q.result == SF_ERROR && !fail_dest && !q.commits);
        unchanged(p, before);
        unchanged("rb/history.sf3", checkpoint);
        expect_text("first", "old");
        expect_text("second", "old");
        expect_text("last/leaf", "old");
    }
    assert(sf_build(&c, r).result == SF_EXECUTED);
    puts("Rollback: EIO at each sibling, unchanged original inode and timestamps OK");
}
static void long_paths(void) {
    char dest[256];
    memset(dest, 'o', 255);
    dest[255] = 0;
    SF_Task t = {.output = dest, .inputs = SF_ARGS("in"), .argv = SF_ARGS("cp", "in", "{out}")};
    SF_Config c = {.state = "long", .tasks = &t, .count = 1};
    SF_Request r = {.cache = true};
    assert(sf_build(&c, r).started == 1);
    put("in", "edited");
    assert(sf_build(&c, r).result == SF_EXECUTED);
    expect_text(dest, "edited");
    struct stat hist = info("long/history.sf3");
    assert(!remove(dest));
    SF_Report q = sf_build(&c, r);
    assert(q.result == SF_EXECUTED && !q.started && q.restored == 1 && !q.commits);
    unchanged("long/history.sf3", hist);
    expect_text(dest, "edited");
    puts("NAME_MAX: 255-byte output, incremental replacement and repair without commit OK");
}
static void mixed_repair(void) {
    SF_Task t[] = {
        {.inputs = SF_ARGS("a.in"), .output = "a.out", .argv = SF_ARGS("cp", "a.in", "{out}")},
        {.inputs = SF_ARGS("b.in"), .output = "b.out", .argv = SF_ARGS("cp", "b.in", "{out}")}};
    SF_Config c = {.tasks = t, .count = 2, .state = "mixed"};
    SF_Request r = {.cache = true, .jobs = 1};
    put("a.in", "A");
    put("b.in", "B");
    assert(sf_build(&c, r).started == 2);
    assert(!remove("a.out"));
    put("b.in", "B2");
    SF_Report q = sf_build(&c, r);
    assert(q.started == 1 && q.restored == 1 && q.commits == 1);
    expect_text("a.out", "A");
    expect_text("b.out", "B2");
    assert(!remove("b.out"));
    q = sf_build(&c, r);
    assert(!q.started && q.restored == 1 && !q.commits);
    expect_text("b.out", "B2");
    puts("Mixed repair + execution: one checkpoint, new object cached OK");
}
static void escapes(void) {
    put("rule", "sf: in a\\\\b a\\:b a\\ b\n");
    sfz_Dictionary d = {0};
    SF_Paths deps = {0};
    assert(sfz_depfile("rule", &deps, &d) && deps.n == 4);
    assert(!strcmp(deps.v[1], "a\\b") && !strcmp(deps.v[2], "a:b") && !strcmp(deps.v[3], "a b"));
    free(deps.v);
    free(d.index.v);
    sfz_release_arena(&d.storage);
    puts("Depfile escapes: double backslash, colon and space OK");
}
static void modes(void) {
    char *cwd = sf_cwd(), *store = sf_path_join(cwd, "cache");
    SF_Task t = {.output = "out",
                 .inputs = SF_ARGS("input"),
                 .argv = SF_ARGS("sh", "-ec", "cat input > \"$1\"", "gen", "{out}")};
    SF_Config c = {.state = "db", .tasks = &t, .count = 1, .environment = SF_ARGS("PATH")};
    SF_Request r = {.shared = {.directory = store, .scope = "modes", .group_access = true}};
    mode_t old = umask(0022);
    for (int i = 0; i < 4; i++) {
        char dir[16];
        snprintf(dir, sizeof dir, "work%d", i);
        assert(sf_mkdirs(dir) && sf_chdir(dir));
        put("input", "in");
        assert(!chmod("input", 0644));
        mode_t mask = (i % 2) ? 0077 : 0002;
        umask(mask);
        unsigned observed;
        assert(sfz_creation_mask(&observed) && observed == (unsigned)mask);
        SF_Report q = sf_build(&c, r);
        assert(q.result == SF_EXECUTED && q.shared_hits == (i >= 1) && q.started == (i == 0));
        assert((info("out").st_mode & 0777) == (mask == 0077 ? 0600 : 0664));
        if (i == 0) {
            umask(0077);
            assert(sf_build(&c, r).started == 1 && (info("out").st_mode & 0777) == 0600);
            assert(!remove("out"));
            assert(sf_build(&c, r).shared_hits == 1);
        }
        assert(sf_chdir(cwd));
        umask(0022);
    }
    umask(old);
    free(store);
    free(cwd);
    puts("umask: local invalidation and shared separation across two masks OK");
}
static void remote(void) {
    SF_Task t = {.output = "remote",
                 .inputs = SF_ARGS("in"),
                 .argv = SF_ARGS("sh", "{out}"),
                 .policy.execution = {
                     .host = "unused.invalid", .identity = "test", .ssh = "./no-ssh-client"}};
    SF_Config c = {.state = "ssh-db", .tasks = &t, .count = 1};
    bool found = false;
    SF_Request r = {.observer = {event, &found}};
    error_path = t.policy.execution.ssh;
    assert(sf_build(&c, r).result == SF_ERROR && found);
    t.argv = SF_ARGS("./no-such-tool", "{out}");
    error_path = t.argv[0];
    found = false;
    assert(sf_build(&c, r).result == SF_ERROR && found);
    t.argv = SF_ARGS("-s", "{out}");
    assert(!sfz_recipe(&t, 1, &r, 0, t.output));
    for (int i = 0; i < 2; i++) {
        char *cwd = sf_cwd();
        put("ticket", "");
        char *argv[] = {"true", NULL};
        char *script = sfz_remote_script(cwd, "ticket", argv, "100", 022);
        char *args[] = {i ? "bash" : "sh", "-c", script, NULL};
        SF_Process process = {0};
        int exit_code;
        assert(sf_process_start(&(SF_Command){.argv = args}, &process));
        assert(sf_process_wait(&process, &exit_code) && !exit_code && access("ticket", F_OK));
        free(script);
        free(cwd);
    }
    puts("SSH: tool vs client diagnostic, leading hyphen refused, sh/bash acknowledgement OK");
}
static void archives(void) {
    SF_Unit u = {.source = "a.c", .object = "a.o"};
    SF_NativeTarget t = {.kind = SF_ARCHIVE, .output = "lib.a", .units = &u, .unit_count = 1};
    sfz_Arena a = {0};
    assert(!strcmp(sfz_link_target(&a, &t, "cc").argv[1], "rcs"));
    t.archiver = "custom-ar";
    assert(!strcmp(sfz_link_target(&a, &t, "cc").argv[1], "rcs"));
    t.archive_mode = SF_AR_DETERMINISTIC;
    assert(!strcmp(sfz_link_target(&a, &t, "cc").argv[1], "rcsD"));
    t.archiver = NULL;
    t.archive_mode = SF_AR_PORTABLE;
    assert(!strcmp(sfz_link_target(&a, &t, "cc").argv[1], "rcs"));
    sfz_release_arena(&a);
    puts("Archive adapter: default rcs, explicit deterministic and portable modes OK");
}
int main(void) {
    rollback();
    long_paths();
    modes();
    mixed_repair();
    escapes();
    remote();
    archives();
    return 0;
}
