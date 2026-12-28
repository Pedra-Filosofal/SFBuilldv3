#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
int main(int argc, char **argv) {
    const char *flags[] = {getenv("SF_TEST_FLAG"), NULL};
    SF_Project p = {.environment = SF_ARGS("PATH", "CC"), .flags = flags,
                    .output = getenv("SF_TEST_OUTPUT")};
    const char *const libs[] = {"lib/answer.a", NULL};
    if (getenv("WITH_LIB"))
        p.libraries = libs;
    return sf_project_main(argc, argv, p);
}
