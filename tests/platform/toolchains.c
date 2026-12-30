/* In an empty directory, run this as "tools msvc" from an x64 Developer
   Command Prompt or "tools clang-cl" with clang-cl, llvm-lib and lld-link.
   The program under test is a tiny freestanding x64 PE image. */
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
static void errors(void *user, const SF_Event *e) {
    (void)user;
    if (e->kind == SF_EV_ERROR)
        fprintf(stderr, "%s (%s)\n", e->message, e->path ? e->path : "");
}
static SF_Result check(const SF_Config *cfg, void *user) {
    SF_Driver driver = *(const SF_Driver *)user;
    const SF_Task *t = cfg->tasks;
    assert(cfg->count == 4 && t[0].policy.toolchain.driver == driver);
    assert(!strcmp(t[0].output, "db.obj/bin/answer.lib/src/f.c.obj"));
    assert(!strcmp(t[1].inputs[0], t[0].output));
    assert(!strcmp(t[3].inputs[1], t[1].output));
    assert(t[0].policy.discovery == (driver == SF_DRIVER_MSVC ? SF_DEP_MSVC : SF_DEP_GNU));
    assert(!strcmp(t[0].argv[1], "/DVALUE=7") && !strcmp(t[0].argv[2], "/I"));
    assert(!strcmp(t[1].argv[2], "/OUT:{out}") && !strcmp(t[3].argv[2], "/OUT:{out}"));
    return SF_REUSED;
}
int main(int argc, char **argv) {
    assert(argc == 2 && (!strcmp(argv[1], "msvc") || !strcmp(argv[1], "clang-cl")));
    SF_Driver driver = !strcmp(argv[1], "msvc") ? SF_DRIVER_MSVC : SF_DRIVER_CLANG_CL;
    SF_Toolchain tools = {.driver = driver,
                          .identity = "x64-v1",
                          .compiler = getenv("SF_TEST_CC"),
                          .archiver = getenv("SF_TEST_AR"),
                          .linker = getenv("SF_TEST_LD"),
                          .compile_flags = SF_ARGS("/DVALUE=7")};
    assert(sf_mkdirs("src") && sf_mkdirs("my headers"));
    put("src/f.c", "#include \"answer.h\"\nint f(void){return VALUE+N;}\n");
    put("my headers/answer.h", "#define N 3\n");
    put("src/main.c", "int f(void); int entry(void){return f();}\n");
    SF_Unit a = {.source = "src/f.c"};
    SF_Unit b = {.source = "src/main.c", .object = "bin/main.obj"};
    SF_NativeTarget targets[] = {{.kind = SF_ARCHIVE,
                                  .units = &a,
                                  .unit_count = 1,
                                  .output = "bin/answer.lib",
                                  .toolchain = tools},
                                 {.kind = SF_EXECUTABLE,
                                  .units = &b,
                                  .unit_count = 1,
                                  .output = "bin/demo.exe",
                                  .links = SF_LINKS(&targets[0]),
                                  .toolchain = tools,
                                  .link_flags = SF_ARGS("/entry:entry", "/nodefaultlib",
                                                        "/subsystem:console", "/incremental:no")}};
    SF_Native project = {.state = "db",
                         .targets = targets,
                         .count = 2,
                         .roots = SF_ARGS("src"),
                         .includes = SF_ARGS("my headers")};
    assert(sf_native_visit(&project, check, &driver) == SF_REUSED);
    SF_Request req = {.observer = {errors, NULL}, .jobs = 2};
    SF_Report q = sf_native_build(&project, req);
    assert(q.result == SF_EXECUTED && q.started == 4);
    FILE *f = fopen("bin/demo.exe", "rb");
    assert(f && fgetc(f) == 'M' && fgetc(f) == 'Z' && !fclose(f));
    assert(sf_native_build(&project, req).reused == 4);
    put("my headers/answer.h", "#define N 5\n");
    q = sf_native_build(&project, req);
    assert(q.result == SF_EXECUTED && q.started == 3 && q.reused == 1);
    targets[0].toolchain.identity = "x64-v2";
    assert(sf_native_build(&project, req).started >= 2);
    req.mode = SF_CLEAN;
    assert(sf_native_build(&project, req).result == SF_EXECUTED);
    puts("CL toolchain: compile, header with spaces, static library, PE link, reuse, SDK and clean "
         "OK");
    return 0;
}
