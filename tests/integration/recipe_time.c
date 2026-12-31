/* Exercise every timestamp comparison without depending on wall-clock timing. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
#include <stdio.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
int main(void) {
    volatile long sec = 10;
    struct timespec base = {.tv_sec = sec, .tv_nsec = 100};
    struct timespec same = base;
    struct timespec later_ns = {.tv_sec = sec, .tv_nsec = 101};
    struct timespec earlier_ns = {.tv_sec = sec, .tv_nsec = 99};
    struct timespec later_sec = {.tv_sec = sec + 1, .tv_nsec = 0};
    struct timespec earlier_sec = {.tv_sec = sec - 1, .tv_nsec = 999};
    assert(!sfz_later(base, same));
    assert(sfz_later(later_ns, base));
    assert(!sfz_later(earlier_ns, base));
    assert(sfz_later(later_sec, base));
    assert(!sfz_later(earlier_sec, base));
    assert(!sfz_later(base, later_sec));
    puts("Recipe time: seconds and nanoseconds comparison paths OK");
    return 0;
}
