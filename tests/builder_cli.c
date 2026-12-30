/* A diamond of static libraries and two separate executable targets. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

static SF_Target *branch(SF_Builder *b, const char *name, SF_Target *base) {
    SF_Target *t = sf_library(b, name);
    char flag[64];
    snprintf(flag, sizeof flag, "-DFUNCTION=%s", name);
    sf_flags(t, flag);
    sf_source(t, "lib/branch.c");
    sf_include(t, "include");
    sf_link(t, base);
    return t;
}

/* The second product is a path in argv[2] and just text in argv[3]. */
static int products(int argc, char **argv, bool declared) {
    SF_Task tasks[] = {{.output = "result.txt",
                        .inputs = declared ? SF_ARGS("piece.txt") : NULL,
                        .argv = SF_ARGS(argv[0], "consume", "piece.txt", "piece.txt", "{out}"),
                        .literal_args = SF_LITERAL_ARGS(3)},
                       {.outputs = (SF_Output[]){{"primary.txt", SF_FILE}, {"piece.txt", SF_FILE}},
                        .output_count = 2,
                        .argv = SF_ARGS(argv[0], "produce", "{out:0}", "{out:1}")}};
    SF_Native graph = {.state = "graph", .tasks = tasks, .task_count = 2};
    argv[1] = argv[0];
    return sf_native_main(argc - 1, argv + 1, &graph);
}
static int write_value(const char *path, int value) {
    FILE *f = fopen(path, "wb");
    return !f || fputc(value, f) == EOF || fclose(f);
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "produce"))
        return write_value(argv[2], 'A') || write_value(argv[3], 'B');
    if (argc == 5 && !strcmp(argv[1], "consume")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f || fgetc(f) != 'B' || fclose(f) || strcmp(argv[3], "piece.txt"))
            return 1;
        return write_value(argv[4], 'C');
    }
    if (argc > 1 && (!strcmp(argv[1], "declared") || !strcmp(argv[1], "undeclared")))
        return products(argc, argv, !strcmp(argv[1], "declared"));
    SF_Builder b = {0};
#if defined(_MSC_VER) && defined(__clang__)
    b.toolchain.driver = SF_DRIVER_CLANG_CL;
#elif defined(_MSC_VER)
    b.toolchain.driver = SF_DRIVER_MSVC;
#endif
    SF_Target *base = sf_library(&b, "base");
    sf_sources_add(base, "lib/base");
    SF_Target *left = branch(&b, "first", base);
    SF_Target *right = branch(&b, "second", base);
    SF_Target *demo = sf_executable(&b, "demo");
    sf_sources_add(demo, "demo");
    sf_link(demo, left);
    sf_link(demo, right);
    sf_test(&b, "sum", demo);
    SF_Target *other = sf_executable(&b, "other");
    sf_source(other, "other.c");
    sf_test_args(&b, "args", other, SF_ARGS("one argument"));
    return sf_builder_main(argc, argv, &b);
}
