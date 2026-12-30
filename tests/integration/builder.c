#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static void source(const char *path) {
    FILE *f = fopen(path, "w");
    assert(f && fputs("int f(void) { return 1; }\n", f) >= 0 && !fclose(f));
}
int main(int argc, char **argv) {
    (void)argc;
    char *compiler = sf_executable_path(argv[0]);
    assert(compiler && sf_mkdirs("src"));
    source("src/one.c");
    SF_Builder b = {.toolchain.compiler = compiler};
    SF_Target *app = sf_executable(&b, "demo");
    sf_sources_add(app, "src");
    SF_Request plan = {.mode = SF_PLAN, .targets = SF_ARGS("demo")};
    SF_Report r = sf_builder_build(&b, plan);
    assert(r.result == SF_PENDING && r.pending == 2);
    source("src/two.c");
    assert(sf_builder_build(&b, plan).pending == 3);
    for (int i = 0; i < 64; i++) {
        char name[32];
        snprintf(name, sizeof name, "other%d", i);
        SF_Target *other = sf_executable(&b, name);
        sf_source(other, "src/one.c");
    }
    sf_target_output(app, "out/custom");
    sf_flags(app, "-Wall");
    assert(sf_builder_build(&b, plan).pending == 3);
    assert(sf_builder_build(&b, (SF_Request){.mode = SF_PLAN}).pending == 131);
    sf_builder_free(&b);
    sf_builder_free(&b);
    SF_Target *a = sf_library(&b, "a");
    SF_Target *c = sf_library(&b, "c");
    sf_link(a, c);
    sf_link(c, a);
    assert(sf_builder_build(&b, plan).result == SF_ERROR);
    sf_builder_free(&b);
    SF_Builder foreign = {0};
    sf_link(sf_executable(&b, "demo"), sf_library(&foreign, "lib"));
    assert(sf_builder_build(&b, plan).result == SF_ERROR);
    sf_builder_free(&b);
    sf_builder_free(&foreign);
    free(compiler);
    puts("Builder: repeated translation, rescanning, stable handles and invalid links OK");
    return 0;
}
