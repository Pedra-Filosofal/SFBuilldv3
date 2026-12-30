#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    SF_Builder b = {.state = ".sf-v3/library", .roots = SF_ARGS("src")};
    SF_Target *sum = sf_library(&b, "sum");
    sf_source(sum, "src/sum.c");
    sf_include(sum, "include");

    SF_Target *demo = sf_executable(&b, "demo");
    sf_source(demo, "src/main.c");
    sf_include(demo, "include");
    sf_link(demo, sum);
    sf_test(&b, "smoke", demo);
    return sf_builder_main(argc, argv, &b);
}
