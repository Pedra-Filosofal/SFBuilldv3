#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
#include <stdio.h>
#include <string.h>

/* The same executable acts as the generator in a child process. */
static int generate(const char *source, const char *header) {
    FILE *in = fopen("src/number.txt", "r");
    if (!in)
        return 1;
    unsigned n;
    int read = fscanf(in, "%6u", &n);
    if (fclose(in) || read != 1)
        return 1;
    FILE *c = fopen(source, "w");
    if (!c)
        return 1;
    int wrote = fputs("#include \"answer.h\"\nint answer(void) { return ANSWER; }\n", c);
    if (fclose(c) || wrote < 0)
        return 1;
    FILE *h = fopen(header, "w");
    if (!h)
        return 1;
    wrote = fprintf(h, "#define ANSWER %u\n", n);
    return fclose(h) || wrote < 0;
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "generate"))
        return generate(argv[2], argv[3]);

    SF_Output files[] = {{"gen/answer.c", SF_FILE}, {"gen/answer.h", SF_FILE}};
    SF_Projection bytes[] = {SF_CONTENT};
    SF_Task generators[] = {{SF_OUTPUTS(files), .inputs = SF_ARGS("src/number.txt"),
                             SF_PROJECTIONS(bytes),
                             .argv = SF_ARGS(argv[0], "generate", "{out:0}", "{out:1}")}};
    SF_Unit main_units[] = {{.source = "src/main.c"}};
    SF_Unit answer[] = {{.source = "gen/answer.c", .inputs = SF_ARGS("gen/answer.h")}};
    enum { APP, ANSWER };
    SF_NativeTarget targets[] = {
        [APP] = {.name = "app",
                 .kind = SF_EXECUTABLE,
                 .output = "bin/app",
                 SF_UNITS(main_units),
                 .links = SF_LINKS(&targets[ANSWER])},
        [ANSWER] = {
            .name = "answer", .kind = SF_ARCHIVE, .output = "bin/libanswer.a", SF_UNITS(answer)}};
    SF_Test tests[] = {{"smoke", SF_ARGS("{app}")}};
    SF_Native native = {.state = ".sf-native",
                        .roots = SF_ARGS("src"),
                        SF_TARGETS(targets),
                        SF_CUSTOM_TASKS(generators),
                        SF_TESTS(tests)};
    return sf_native_main(argc, argv, &native);
}
