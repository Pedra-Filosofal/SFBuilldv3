
/* Independent equality oracle for the two-output case. */
static bool same(SF_Digest a, SF_Digest b) {
    for (size_t i = 0; i < sizeof a.bytes; ++i)
        if (a.bytes[i] != b.bytes[i])
            return 0;
    return 1;
}
static bool matches(SF_Evidence a, SF_Evidence b) {
    return a.complete && a.present && b.complete && b.present && same(a.action, b.action) &&
           same(a.product, b.product);
}
#ifdef LEAN_ORACLE
static unsigned residual(SF_Evidence a, SF_Evidence b) {
    /* havoc_object writes raw storage. Use truth values for the quotient. */
    return (a.complete ? 1u : 0u) + (a.present ? 2u : 0u) + (b.complete ? 4u : 0u) +
           (b.present ? 8u : 0u) + (same(a.action, b.action) ? 0u : 16u) +
           (same(a.product, b.product) ? 0u : 32u);
}
#endif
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
#ifdef LEAN_ORACLE
    unsigned x = residual(now[0], old[0]), y = residual(now[1], old[1]);
    unsigned gate = (c.completed ? 1u : 0u) + (c.fenced ? 2u : 0u) +
                    (same(c.context_before, c.context_after) ? 0u : 4u);
    unsigned expected = lean_gate[gate];
    if (!expected)
        expected = lean_failure[x];
    if (!expected)
        expected = lean_failure[y];
    __CPROVER_assert(d.result + 1 + 4 * (int)d.reason == lean_decision[x],
                     "Lean decision and reason");
    __CPROVER_assert(a.reason == expected, "Lean acceptance reason and priority");
#endif
    return 0;
}
