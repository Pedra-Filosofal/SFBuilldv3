#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--bench-masks")) {
        printf("%d,%d\n", (int)SF_BUILD_SEARCH_MASK, (int)SF_BUILD_REDUCTION_MASK);
        return 0;
    }
    SF_Project project = {.cc = getenv("CC"), .flags = SF_ARGS("-std=c11", "-O0")};
    return sf_project_main(argc, argv, project);
}
