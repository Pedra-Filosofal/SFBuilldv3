#include <string.h>
static bool sfz_equal(SF_Digest a, SF_Digest b) {
    return memcmp(a.bytes, b.bytes, sizeof a.bytes) == 0;
}
SF_FpDiag sf_decide(const SF_Evidence *now, const SF_Evidence *old) {
    if (!now || !now->complete)
        return (SF_FpDiag){SF_ERROR, SF_INCOMPLETE};
    if (!old || !old->complete || !old->present)
        return (SF_FpDiag){SF_PENDING, SF_COLD};
    if (!sfz_equal(now->action, old->action))
        return (SF_FpDiag){SF_PENDING, SF_ACTION_CHANGED};
    if (!now->present)
        return (SF_FpDiag){SF_PENDING, SF_MISSING};
    if (!sfz_equal(now->product, old->product))
        return (SF_FpDiag){SF_PENDING, SF_PRODUCT_CHANGED};
    return (SF_FpDiag){SF_REUSED, SF_MATCH};
}
SF_FpDiag sf_accept(const SF_Acceptance *c) {
    if (!c || !c->completed || !c->count || !c->produced || !c->observed)
        return (SF_FpDiag){SF_ERROR, SF_INCOMPLETE};
    if (!c->fenced)
        return (SF_FpDiag){SF_ERROR, SF_UNCONFIRMED};
    if (!sfz_equal(c->context_before, c->context_after))
        return (SF_FpDiag){SF_ERROR, SF_UNSTABLE};
    for (size_t i = 0; i < c->count; i++) {
        const SF_Evidence *a = c->produced + i, *b = c->observed + i;
        if (!a->complete || !b->complete || !a->present || !b->present)
            return (SF_FpDiag){SF_ERROR, SF_INCOMPLETE};
        if (!sfz_equal(a->action, b->action))
            return (SF_FpDiag){SF_ERROR, SF_UNSTABLE};
        if (!sfz_equal(a->product, b->product))
            return (SF_FpDiag){SF_ERROR, SF_PRODUCT_CHANGED};
    }
    return (SF_FpDiag){SF_EXECUTED, SF_MATCH};
}
const char *sf_reason(SF_Reason r) {
    static const char *const text[] = {"match",
                                       "no history",
                                       "action changed",
                                       "missing product",
                                       "product changed",
                                       "forced",
                                       "producer pending",
                                       "incomplete evidence",
                                       "unstable context",
                                       "unconfirmed execution",
                                       "provisional output from --fast"};
    return (unsigned)r < sizeof text / sizeof *text ? text[r] : "invalid reason";
}
