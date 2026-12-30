#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    SF_Test tests[] = {{"smoke", SF_ARGS("{app}")},
                       {"greeting", SF_ARGS("{app}", "--check-greeting")}};
    SF_Project app = {.flags = SF_ARGS("-std=c11", "-Wall"), SF_TESTS(tests)};
    return sf_project_main(argc, argv, app);
}
