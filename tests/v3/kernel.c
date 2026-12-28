/* Portable check of the V3 public API with two independent outputs. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static void pair(unsigned bits, SF_Evidence *now, SF_Evidence *old, unsigned byte) {
    *now = (SF_Evidence){.complete = !!(bits & 1), .present = !!(bits & 2)};
    *old = (SF_Evidence){.complete = !!(bits & 4), .present = !!(bits & 8)};
    now->action.bytes[byte] = (bits & 16) != 0;
    now->product.bytes[31 - byte] = (bits & 32) != 0;
}
int main(void) {
    SF_Evidence now[2], old[2];
    for (unsigned n = 0; n < 32768; n++) {
        unsigned a = n & 63, b = (n >> 6) & 63;
        pair(a, now, old, n % 32);
        pair(b, now + 1, old + 1, 31 - n % 32);
        SF_Acceptance c = {.produced = old,
                           .observed = now,
                           .count = 2,
                           .completed = !!(n & 4096),
                           .fenced = !!(n & 8192)};
        c.context_after.bytes[13] = (n & 16384) != 0;
        /* Each pair agrees when all four availability bits are set
           and both change bits are clear. Either output can veto acceptance. */
        SF_FpDiag d = sf_decide(now, old);
        assert((d.result == SF_REUSED) == (a == 15));
        assert((d.result == SF_ERROR) == !(a & 1));
        assert((d.reason == SF_MATCH) == (a == 15));
        SF_FpDiag check = sf_accept(&c);
        bool accept = a == 15 && b == 15 && (n >> 12) == 3;
        assert(check.result == (accept ? SF_EXECUTED : SF_ERROR));
        assert((check.reason == SF_MATCH) == accept);
    }
    assert(sf_decide(NULL, NULL).result == SF_ERROR);
    assert(sf_accept(NULL).result == SF_ERROR);
    printf("SFBuild %s: 32768 two-output cases OK\n", SF_BUILD_VERSION);
    return 0;
}
