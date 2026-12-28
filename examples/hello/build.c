#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    return sf_project_main(argc, argv, (SF_Project){.flags = SF_ARGS("-std=c11", "-Wall")});
}
