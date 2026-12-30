/* Verify the translation without invoking a compiler or touching the workspace. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static SF_Result inspect(const SF_Config *cfg, void *unused) {
    (void)unused;
    assert(cfg->count == 7);
    const SF_Task *t = cfg->tasks;
    assert(!strcmp(t[0].output, "build.obj/bin/app/src/a/file.c.o"));
    assert(!strcmp(t[1].output, "build.obj/bin/app/src/b/file.c.o"));
    assert(!strcmp(t[3].output, "build.obj/lib/a.a/src/a/file.c.o"));
    assert(!strcmp(t[5].output, "custom/file.o"));
    assert(!strcmp(t[4].inputs[0], t[3].output));
    const char *expected[] = {t[0].output, t[1].output, "lib/b.a", "lib/a.a", "external.a"};
    for (size_t i = 0; i < SF_COUNT_OF(expected); i++) {
        assert(!strcmp(t[2].inputs[i], expected[i]));
        assert(!strcmp(t[2].argv[i + 1], expected[i]));
    }
    assert(!t[2].inputs[SF_COUNT_OF(expected)]);
    return SF_REUSED;
}

int main(void) {
    SF_Unit src[] = {{.source = "src/a/file.c"}, {.source = "src/b/file.c"}};
    SF_Unit custom = {.source = "src/b/file.c", .object = "custom/file.o"};
    SF_NativeTarget targets[] = {
        {.output = "bin/app",
         .cc = "cc",
         SF_UNITS(src),
         .links = SF_LINKS(&targets[2], &targets[1]),
         .libraries = SF_ARGS("external.a")},
        {.output = "lib/a.a", .cc = "cc", .kind = SF_ARCHIVE, .units = src, .unit_count = 1},
        {.output = "lib/b.a", .cc = "cc", .kind = SF_ARCHIVE, .units = &custom, .unit_count = 1}};
    SF_Native project = {.state = "build", SF_TARGETS(targets)};
    assert(sf_native_visit(&project, inspect, NULL) == SF_REUSED);
    assert(!src[0].object && !src[1].object);
    SF_NativeTarget foreign = targets[1];
    targets[0].links = SF_LINKS(&foreign);
    assert(sf_native_visit(&project, inspect, NULL) == SF_ERROR);
    targets[0].links = SF_LINKS(&targets[0]);
    assert(sf_native_visit(&project, inspect, NULL) == SF_ERROR);
    targets[0].links = SF_LINKS(&targets[1]);
    targets[1].links = SF_LINKS(&targets[2]);
    assert(sf_native_visit(&project, inspect, NULL) == SF_ERROR);
    targets[1].links = NULL;
    targets[1].kind = SF_EXECUTABLE;
    assert(sf_native_visit(&project, inspect, NULL) == SF_ERROR);
    puts("Native objects and ordered target references OK");
    return 0;
}
