#define SF_BUILD_IMPLEMENTATION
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
static void diagnostics(void *unused, const SF_Event *event) {
    (void)unused;
    if (event->kind == SF_EV_ERROR || event->kind == SF_EV_WARNING)
        fprintf(stderr, "%s  %s\n", event->path ? event->path : "build", event->message);
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "generate"))
        return generate(argv[2], argv[3]);

    SF_Output files[] = {{"gen/answer.c", SF_FILE}, {"gen/answer.h", SF_FILE}};
    SF_Projection bytes[] = {SF_CONTENT};
    SF_Task generator = {.outputs = files,
                         .output_count = 2,
                         .inputs = SF_ARGS("src/number.txt"),
                         .projections = bytes,
                         .projection_count = 1,
                         .argv = SF_ARGS(argv[0], "generate", "{out:0}", "{out:1}")};
    SF_Unit main_unit = {.source = "src/main.c", .object = "obj/main.o"};
    SF_Unit answer = {
        .source = "gen/answer.c", .object = "obj/answer.o", .inputs = SF_ARGS("gen/answer.h")};
    SF_NativeTarget targets[] = {
        {.kind = SF_EXECUTABLE,
         .output = "bin/app",
         .units = &main_unit,
         .unit_count = 1,
         .libraries = SF_ARGS("bin/libanswer.a")},
        {.kind = SF_ARCHIVE, .output = "bin/libanswer.a", .units = &answer, .unit_count = 1}};
    SF_Native native = {.state = ".sf-native",
                        .roots = SF_ARGS("src"),
                        .targets = targets,
                        .count = 2,
                        .tasks = &generator,
                        .task_count = 1};
    SF_Request request = {.jobs = 4, .cache = true, .observer = {diagnostics, NULL}};
    if (argc == 2 && !strcmp(argv[1], "clean"))
        request.mode = SF_CLEAN;
    else if (argc == 2 && !strcmp(argv[1], "verify"))
        request.mode = SF_VERIFY;
    else if (argc != 1) {
        fputs("Uso  ./build [clean|verify]\n", stderr);
        return 2;
    }
    SF_Report r = sf_native_build(&native, request);
    printf("Execuções %zu | Reusos %zu | Reparos %zu\n", r.started, r.reused, r.restored);
    return r.result == SF_ERROR;
}
