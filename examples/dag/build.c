#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#include <stdio.h>

static void log_step(void *u, const SF_Event *e) {
    (void)u;
    if (e->path)
        fprintf(stderr, "%s %s\n", e->path, e->message ? e->message : "");
}
int main(void) {
    /* Out-of-order declaration. Shell-free POSIX commands. */
    SF_Task t[] = {{.output = "out/result",
                    .inputs = SF_ARGS("out/normalized"),
                    .argv = SF_ARGS("cp", "out/normalized", "{out}")},
                   {.output = "out/normalized",
                    .inputs = SF_ARGS("src/input.txt"),
                    .argv = SF_ARGS("sort", "-o", "{out}", "src/input.txt")}};
    SF_Config c = {.state = ".sf3",
                   .tasks = t,
                   .count = 2,
                   .environment = SF_ARGS("PATH", "LANG", "LC_ALL", "LC_COLLATE", "LC_CTYPE",
                                          "POSIXLY_CORRECT")};
    SF_Request r = {.cache = true, .observer = {log_step, NULL}};
    return sf_build(&c, r).result == SF_ERROR;
}
