#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"

static void diagnostic(void *user, const SF_Event *e) {
    (void)user;
    if (e->kind == SF_EV_ERROR || e->kind == SF_EV_WARNING)
        fprintf(stderr, "%s  %s\n", e->path ? e->path : "build", e->message);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    const char *app = "bin/demo.exe";
#else
    const char *app = "bin/demo";
#endif
    SF_Unit math[] = {{.source = "src/sum.c"}};
    SF_Unit main_units[] = {{.source = "src/main.c"}};
    enum { SUM, DEMO };
    SF_NativeTarget targets[] = {
        [SUM] = {.kind = SF_ARCHIVE, .output = "bin/libsum.a", SF_UNITS(math)},
        [DEMO] = {.kind = SF_EXECUTABLE, .output = app, SF_UNITS(main_units),
                  .links = SF_LINKS(&targets[SUM])}};
    SF_Native project = {.state = ".sf-v3/library", .roots = SF_ARGS("src"),
                         .includes = SF_ARGS("include"), SF_TARGETS(targets)};
    SF_Request request = {.observer = {diagnostic, NULL}};
    const char *only_sum[] = {targets[SUM].output, NULL};
    if (argc == 2 && !strcmp(argv[1], "clean"))
        request.mode = SF_CLEAN;
    else if (argc == 2 && !strcmp(argv[1], "sum"))
        request.targets = only_sum;
    else if (argc != 1) {
        fputs("Usage: build [sum|clean]\n", stderr);
        return 2;
    }
    SF_Report report = sf_native_build(&project, request);
    printf("%zu reused, %zu executed, %zu failed\n", report.reused, report.started, report.failed);
    return report.result == SF_ERROR;
}
