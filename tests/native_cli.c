/* Native CLI fixture used by tests/cli_ux.py to exercise front overrides. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    SF_Unit units[] = {{.source = "src/main.c"}};
    SF_NativeTarget targets[] = {
        {.name = "app",
         .kind = SF_EXECUTABLE,
#ifdef _WIN32
         .output = "bin/native-app.exe",
#else
         .output = "bin/native-app",
#endif
         SF_UNITS(units)}};
    SF_Native project = {.state = "native-db",
                         .roots = SF_ARGS("src"),
                         SF_TARGETS(targets)};
    return sf_native_main(argc, argv, &project);
}
