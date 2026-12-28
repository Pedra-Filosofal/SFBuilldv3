
/* Independent equality oracle for the two-output case. */
static bool same(SF_Digest a, SF_Digest b) {
    for (size_t i = 0; i < sizeof a.bytes; ++i)
        if (a.bytes[i] != b.bytes[i])
            return 0;
    return 1;
}
static bool matches(SF_Evidence a, SF_Evidence b) {
    return a.complete && a.present && b.complete && b.present &&
           same(a.action, b.action) && same(a.product, b.product);
}
int main(void) {
    SF_Evidence now[2], old[2];
    SF_Acceptance c;
    __CPROVER_havoc_object(&now);
    __CPROVER_havoc_object(&old);
    __CPROVER_havoc_object(&c);
    c.produced = old;
    c.observed = now;
    c.count = 2;
    SF_FpDiag d = sf_decide(now, old);
    __CPROVER_assert((d.result == SF_REUSED) == matches(now[0], old[0]), "reuse iff matching");
    __CPROVER_assert((d.result == SF_ERROR) == !now[0].complete, "incomplete observation");
    bool accept = c.completed && c.fenced && same(c.context_before, c.context_after) &&
                  matches(now[0], old[0]) && matches(now[1], old[1]);
    SF_FpDiag a = sf_accept(&c);
    __CPROVER_assert(a.result == (accept ? SF_EXECUTED : SF_ERROR), "both products required");
    __CPROVER_assert((a.reason == SF_MATCH) == accept, "acceptance reason");
    return 0;
}
