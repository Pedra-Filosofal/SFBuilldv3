/* Bootstrap a starter workspace with sf init. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    return sf_project_main(argc, argv, (SF_Project){0});
}
