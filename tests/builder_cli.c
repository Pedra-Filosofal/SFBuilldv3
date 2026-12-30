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

int main(int argc, char **argv) {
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
