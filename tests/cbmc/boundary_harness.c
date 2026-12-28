/* Check the actual in-buffer paths. Reaching I/O invalidates these bounds. */
static void wire_fields(void) {
    size_t x;
    unsigned char available, raw[4];
    __CPROVER_havoc_object(&x);
    __CPROVER_havoc_object(&available);
    __CPROVER_havoc_object(&raw);
    __CPROVER_assume(available <= 4);
    sfz_Writer w = {.ok = true};
    sfz_write32(&w, x);
    __CPROVER_assert(w.ok == (x <= 1000000), "writer domain");
    __CPROVER_assert(w.used == (w.ok ? 4 : 0) && w.total == w.used, "no partial field");
    if (w.ok) {
        size_t rest = x;
        for (unsigned i = 0; i < 4; ++i) {
            __CPROVER_assert(w.block[i] == rest % 256, "little endian encoding");
            rest /= 256;
        }
    }
    sfz_Wire r = {.n = available, .end = available};
    for (unsigned i = 0; i < 4; ++i)
        r.block[i] = raw[i];
    uint32_t value = 19;
    bool ok = sfz_get32(&r, &value);
    __CPROVER_assert(ok == (available == 4), "truncated fields rejected");
    __CPROVER_assert(r.at == (ok ? 4 : 0) && r.pos == r.at, "reader position");
    uint32_t decoded = raw[0] + 256u * raw[1] + 65536u * raw[2] + 16777216u * raw[3];
    __CPROVER_assert(value == (ok ? decoded : 19), "little endian decoding or no mutation");
}

/* Capacities divide 12. Express utilization in exact twelfths. A rank
   combines utilization and distance from the head of the rotation. */
static void dispatch(void) {
    SF_Worker workers[3] = {0};
    SF_Distributed d = {.workers = workers, .n = 3};
    size_t busy[3];
    unsigned char next, occupied[3], capacity[3];
    unsigned rank[3], weight[] = {0, 12, 6, 4, 3};
    __CPROVER_havoc_object(&next);
    __CPROVER_havoc_object(&occupied);
    __CPROVER_havoc_object(&capacity);
    next &= 3;
    __CPROVER_assume(next < 3);
    for (unsigned i = 0; i < 3; ++i) {
        unsigned slots = (capacity[i] & 3u) + 1;
        busy[i] = occupied[i] & 7u;
        workers[i].slots = slots;
        __CPROVER_assume(busy[i] <= workers[i].slots);
        unsigned load = (unsigned)busy[i] * weight[workers[i].slots];
        rank[i] = 3 * load + (i + 3 - (unsigned)next) % 3;
    }
    size_t pick = sfz_choose_worker(&d, busy, next);
    __CPROVER_assert(pick == SIZE_MAX || pick < 3, "worker index");
    if (pick != SIZE_MAX)
        __CPROVER_assert(rank[pick] < 36, "never oversubscribe");
    for (unsigned j = 0; j < 3; ++j)
        __CPROVER_assert(pick == SIZE_MAX ? rank[j] >= 36 : rank[pick] <= rank[j],
                         "minimum load, rotated tie or no capacity");
}

int main(void) {
    wire_fields();
    dispatch();
    return 0;
}
