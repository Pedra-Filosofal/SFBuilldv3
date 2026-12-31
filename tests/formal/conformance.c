/* Run only inside the disposable workspace created by tools/check.py.
   No expected results are linked into this translation unit. */
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static bool bit(unsigned n, unsigned k) {
    return ((n >> k) & 1u) != 0;
}
static SF_Digest label(unsigned n) {
    SF_Digest d = {0};
    d.bytes[31] = (unsigned char)n;
    return d;
}
static unsigned kernel(unsigned n) {
    SF_Evidence now[2], old[2];
    for (unsigned i = 0; i < 2; i++) {
        unsigned v = n >> (6 * i);
        now[i] = (SF_Evidence){label(bit(v, 4)), label(bit(v, 5)), bit(v, 0), bit(v, 1)};
        old[i] = (SF_Evidence){.complete = bit(v, 2), .present = bit(v, 3)};
    }
    SF_Acceptance c = {.context_after = label(bit(n, 14)),
                       .produced = old,
                       .observed = now,
                       .count = 2,
                       .completed = bit(n, 12),
                       .fenced = bit(n, 13)};
    SF_FpDiag d = sf_decide(now, old), a = sf_accept(&c);
    return (d.result + 1) + 4 * d.reason + 64 * ((a.result + 1) + 4 * a.reason);
}

static const char *names[] = {"z", "a", "m"};
static const char *cmd[] = {"tool", "{out}", NULL};
static const char *pair_cmd[] = {"tool", "{out}", "{out:1}", NULL};
static const SF_Output pair_out[] = {{"z", SF_FILE}, {"a", SF_FILE}};
static const SF_Task pair_task = {.outputs = pair_out, .output_count = 2, .argv = pair_cmd};

typedef struct {
    SF_Config cfg;
    SF_Request request;
    sfz_Graph g;
    sfz_History history;
    SF_Context ctx;
    SF_ObsEpoch epoch;
} Fixture;

static bool prepare(Fixture *f, const SF_Task *tasks, size_t count, const char *const *targets) {
    f->cfg = (SF_Config){.state = "db", .tasks = tasks, .count = count};
    f->request = (SF_Request){.mode = SF_PLAN, .targets = targets};
    f->ctx = (SF_Context){
        .cfg = &f->cfg, .request = &f->request, .graph = &f->g, .history = &f->history};
    if (!sfz_declare(&f->cfg, &f->request, &f->g))
        return false;
    sfz_add_value(&f->epoch.tools, "tool", (sfz_Value){.present = true, .hashed = true});
    f->epoch.products = calloc(f->g.products, sizeof(sfz_Value));
    assert(f->epoch.products);
    for (size_t i = 0; i < f->g.products; i++)
        f->epoch.products[i] = (sfz_Value){.present = true, .hashed = true};
    return true;
}
static void release(Fixture *f) {
    sfz_graph_free(&f->g);
    sfz_epoch_free(&f->epoch);
    sfz_history_free(&f->history);
}
static sfz_Record *remember(Fixture *f, size_t u) {
    sfz_History *h = &f->history;
    if (!h->rows)
        h->rows = calloc(f->g.products, sizeof *h->rows);
    assert(h->rows);
    const sfz_Product *o = f->g.out + u;
    assert(sfz_insert(&h->index, o->path, h->count));
    sfz_Record *r = h->rows + h->count++;
    r->path = o->path;
    r->kind = o->kind;
    r->evidence.present = true;
    assert(sfz_action(&f->ctx, o->owner, &f->epoch, NULL, NULL, r, SFZ_LOCAL));
    assert(r->evidence.complete);
    return r;
}

typedef struct {
    unsigned status[3], seen;
} Plan;
static bool visit(void *user, const SF_Provenance *p) {
    Plan *v = user;
    const SF_Explanation *d = p->explanation;
    assert(p->task < 3 && !bit(v->seen, p->task));
    v->seen |= 1u << p->task;
    v->status[p->task] = d->reason;
    if (d->reason == SF_BLOCKED) {
        assert(d->coordinate == SF_COORD_PRODUCER && d->root_coordinate == SF_COORD_OUTPUT);
        assert(d->root_task < 3 && v->status[d->root_task] == SF_MISSING);
        assert(p->action_equal == SF_UNKNOWN && p->result_equal == SF_UNKNOWN);
    }
    assert(p->predicted_current == (d->reason == SF_MATCH));
    return true;
}
static unsigned graph_or_plan(unsigned n, bool plan) {
    Fixture f = {0};
    SF_Task tasks[3] = {0};
    const char *inputs[3][4] = {0}, *targets[4] = {0};
    unsigned nt = 0;
    for (unsigned j = 0; j < 3; j++) {
        unsigned ni = 0;
        for (unsigned i = 0; i < 3; i++)
            if (plan ? (i < j && bit(n, i + j - 1)) : bit(n, 3 * i + j))
                inputs[j][ni++] = names[i];
        tasks[j] = (SF_Task){.output = names[j], .argv = cmd, .inputs = inputs[j]};
        if (bit(n, (plan ? 3 : 9) + j))
            targets[nt++] = names[j];
    }
    unsigned result = 0;
    if (prepare(&f, tasks, 3, targets)) {
        bool seen[3] = {0};
        for (size_t k = 0; k < 3; k++) {
            size_t i = f.g.order[k];
            assert(i < 3 && !seen[i]);
            for (size_t j = 0; inputs[i][j]; j++) {
                size_t parent = sfz_owner(&f.g, inputs[i][j]);
                assert(parent < 3 && seen[parent]);
            }
            seen[i] = true;
            if (f.g.wanted[i])
                result |= 1u << i;
        }
    }
    if (plan) {
        assert(result);
        for (unsigned i = 0; i < 3; i++)
            remember(&f, i);
        for (unsigned i = 0; i < 3; i++)
            f.epoch.products[i].present = !bit(n, 6 + i);
        Plan v = {{15, 15, 15}, 0};
        f.request.provenance = visit;
        f.request.provenance_user = &v;
        SF_Execution x = {0};
        SF_Report rep = {0};
        sfz_execution_init(&x, &f.ctx, 2);
        assert(sfz_execute(&f.ctx, &f.epoch, &x, 2, &rep));
        assert(v.seen == result && x.done == f.g.count && !rep.started && !rep.commits);
        assert(rep.pending + rep.reused == x.done);
        result = v.status[0] + 16 * v.status[1] + 256 * v.status[2];
        sfz_execution_free(&x, 3);
    }
    release(&f);
    return result;
}

static unsigned projection(unsigned n) {
    Fixture f = {0};
    bool generated = bit(n, 2);
    SF_Projection p = (SF_Projection)(n % 4);
    const char *inputs[] = {"a", NULL};
    const char *args[] = {"tool", "{out}", "{dep}", NULL};
    SF_Task tasks[] = {{.output = "z",
                        .argv = args,
                        .inputs = inputs,
                        .projections = &p,
                        .projection_count = 1,
                        .policy.discovery = SF_DEP_GNU},
                       {.output = "a", .argv = cmd}};
    assert(prepare(&f, tasks, 1 + generated, NULL));
    sfz_add_value(&f.epoch.files, "a", (sfz_Value){.present = true, .hashed = true});
    sfz_Value *v = generated ? f.epoch.products + 1 : f.epoch.files.v;
    sfz_KeyMode mode = bit(n, 3) ? SFZ_COMPARE : SFZ_LOCAL;
    /* The depfile repeats the declared edge and must not widen its projection. */
    sfz_Record before = {.deps = inputs, .count = 1}, after = before;
    SF_Digest x, y;
    assert(sfz_action(&f.ctx, 0, &f.epoch, NULL, NULL, &before, mode));
    assert(before.evidence.complete && sfz_input_digest(&f.ctx, &f.epoch, NULL, "a", p, &x));
    *v = (sfz_Value){bit(n, 4), generated || bit(n, 5), label(bit(n, 6)), label(bit(n, 7)),
                     label(bit(n, 8))};
    bool resolved = sfz_action(&f.ctx, 0, &f.epoch, NULL, NULL, &after, mode);
    bool present = sfz_input_digest(&f.ctx, &f.epoch, NULL, "a", p, &y);
    bool equal =
        after.evidence.complete && sfz_equal(before.evidence.action, after.evidence.action);
    unsigned result = resolved + 2 * after.evidence.complete + 4 * equal + 8 * present +
                      16 * (present && sfz_equal(x, y));
    release(&f);
    return result;
}

static unsigned worker(unsigned n) {
    SF_Worker slots[] = {{NULL, 1 + n % 4}, {"worker", 1 + n / 4 % 4}};
    /* The high bit rotates the tie breaker, not the load. */
    size_t busy[] = {n % 512 / 16 % 5, n % 512 / 80};
    SF_Distributed d = {.workers = slots, .n = 2};
    size_t chosen = sfz_choose_worker(&d, busy, bit(n, 9));
    return chosen == SIZE_MAX ? 0 : (unsigned)chosen + 1;
}

static unsigned cache(unsigned n) {
    Fixture f = {0};
    SF_Projection p = bit(n, 3) ? SF_STAMP : SF_DEFAULT;
    SF_Task t = {.output = "z",
                 .argv = cmd,
                 .inputs = SF_ARGS("input"),
                 .projections = &p,
                 .projection_count = 1,
                 .policy.always_run = bit(n, 0)};
    if (bit(n, 1))
        t.policy.execution = (SF_Exec){.host = "node", .identity = "sdk"};
    assert(prepare(&f, &t, 1, NULL));
    f.epoch.tools.v[0].hashed = bit(n, 2);
    sfz_add_value(&f.epoch.files, "input", (sfz_Value){.present = true, .hashed = true});
    f.request.shared.read_only = bit(n, 6);
    sfz_Receipt receipt = {.hit = bit(n, 4), .executed = bit(n, 5)};
    sfz_Record row = {.path = "z"};
    SF_Execution x = {.rows = &row, .receipts = &receipt};
    bool portable = sfz_portable_task(&f.ctx, &f.epoch, 0);
    if (portable) {
        assert(sfz_shared_key(&f.ctx, 0, &f.epoch, NULL, row, &receipt.action));
        receipt.probe = receipt.action;
        receipt.action.bytes[0] ^= !bit(n, 7);
        receipt.probe.bytes[0] ^= !bit(n, 8);
    }
    bool ok = sfz_shared_accept(&f.ctx, 0, &f.epoch, &x);
    release(&f);
    return portable + 2 * ok + 4 * receipt.ready;
}

static unsigned scope(unsigned n) {
    sfz_Record prior = {.scope = label(n % 3)};
    return sfz_scope_matches(&prior, label(n / 3));
}

static unsigned diagnosis(unsigned n, unsigned count) {
    Fixture f = {0};
    const SF_Output outputs[] = {{"z", SF_FILE}, {"a", SF_FILE}, {"m", SF_FILE}, {"k", SF_FILE}};
    const char *args[] = {"tool", "{out}", "{out:1}", "{out:2}", "{out:3}", NULL};
    assert(count == 2 || count == 4);
    args[count + 1] = NULL;
    SF_Task task = {.outputs = outputs, .output_count = count, .argv = args};
    assert(prepare(&f, &task, 1, NULL));
    f.request.explain = true;
    for (unsigned j = 0; j < count; j++) {
        unsigned kind = n % 5;
        n /= 5;
        if (kind == 1)
            continue;
        sfz_Record *r = remember(&f, j);
        if (kind == 2)
            r->evidence.action.bytes[0] ^= 1;
        if (kind == 3)
            f.epoch.products[j].present = false;
        if (kind == 4)
            f.epoch.products[j].value = label(1);
    }
    SF_Execution x = {0};
    sfz_execution_init(&x, &f.ctx, 1);
    SF_FpDiag why;
    assert(sfz_prepare_row(&f.ctx, &f.epoch, &x, 0, &why));
    assert(sfz_describe(&f.ctx, &f.epoch, &x, 0, why));
    SF_Explanation *d = x.causes;
    unsigned result = d->reason;
    if (d->reason == SF_MISSING || d->reason == SF_PRODUCT_CHANGED) {
        assert(d->coordinate == SF_COORD_OUTPUT);
        result += 8 * sfz_lookup(&f.g.producer, d->path);
    }
    sfz_execution_free(&x, 1);
    release(&f);
    return result;
}

static void put(const char *path, unsigned v) {
    FILE *f = fopen(path, "wb");
    assert(f && fputc((int)v, f) != EOF && !fclose(f));
}
static unsigned consume(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        assert(errno == ENOENT);
        return 0;
    }
    int v = fgetc(f);
    assert((v == 1 || v == 2) && fgetc(f) == EOF && !fclose(f));
    assert(!remove(path));
    return (unsigned)v;
}
static unsigned publication(unsigned n) {
    Fixture f = {0};
    assert(prepare(&f, &pair_task, 1, NULL));
    sfz_Undo undo[2] = {0};
    for (unsigned j = 0; j < 2; j++) {
        if (bit(n, j))
            put(names[j], 1);
        if (bit(n, j + 2)) {
            put("stage", 2);
            assert(sfz_install(f.g.out + j, "stage", undo + j));
        }
    }
    assert(sfz_settle(&f.ctx, undo, bit(n, 4)));
    release(&f);
    return consume("z") + 4 * consume("a");
}

static unsigned history(unsigned n) {
    const char *deps[] = {"z", "other", "z"};
    sfz_Record old[3] = {0}, delta[3] = {0};
    sfz_History before = {0}, after = {0};
    for (unsigned j = 0; j < 3; j++) {
        sfz_Record row = {.path = names[j],
                          .kind = (SF_Publication)j,
                          .count = 3,
                          .deps = deps,
                          .scope = label(j)};
        if (bit(n, j)) {
            old[j] = row;
            old[j].provisional = j != 1;
            old[j].evidence.product = label(1);
        }
        if (bit(n, j + 3)) {
            delta[j] = row;
            delta[j].provisional = j == 1;
            delta[j].evidence.product = label(2);
        }
    }
    assert(sfz_save_records("history", &before, old, 3, NULL));
    assert(sfz_load("history", &before));
    assert(sfz_save_records("history", &before, delta, 3, NULL));
    assert(sfz_load("history", &after));
    unsigned result = 0, count = 0;
    for (unsigned j = 0; j < 3; j++) {
        const sfz_Record *r = sfz_previous(&after, names[j]);
        if (!r)
            continue;
        count++;
        assert(r->kind == j && r->count == 3 && sfz_equal(r->scope, label(j)));
        assert(r->provisional == (bit(n, j + 3) ? j == 1 : j != 1));
        for (unsigned k = 0; k < 3; k++)
            assert(!strcmp(r->deps[k], deps[k]));
        result += (unsigned)r->evidence.product.bytes[31] << (2 * j);
    }
    assert(count == after.count);
    sfz_history_free(&before);
    sfz_history_free(&after);
    assert(!remove("history"));
    return result;
}

static unsigned claim(unsigned n) {
    Fixture f = {0};
    SF_Task t = pair_task;
    const char *with_dep[] = {"tool", "{out}", "{out:1}", "{dep}", NULL};
    if (bit(n, 2)) {
        t.policy.discovery = SF_DEP_GNU;
        t.argv = with_dep;
    }
    assert(prepare(&f, &t, 1, NULL));
    SF_Certificate c = {.binding = sfz_binding(&f.cfg, &f.request)};
    if (!bit(n, 0))
        c.binding.bytes[0] ^= 1;
    sfz_Record rows[2] = {0};
    c.claims.rows = rows;
    c.claims.count = bit(n, 1) ? 2 : 1;
    for (unsigned j = 0; j < c.claims.count; j++) {
        rows[j].path = names[j];
        rows[j].kind = bit(n, 3 + j) ? SF_FILE : SF_TREE;
        rows[j].count = bit(n, 5 + j);
        rows[j].deps = cmd;
        assert(sfz_insert(&c.claims.index, names[j], j));
    }
    unsigned result = sfz_claim_shape(&f.ctx, &c);
    free(c.claims.index.v);
    release(&f);
    return result;
}

static unsigned clean(unsigned n) {
    sfz_Record records[2] = {0};
    assert(sf_mkdirs("db"));
    for (unsigned j = 0; j < 2; j++) {
        unsigned state = j ? n / 3 : n % 3;
        put(names[j], 1);
        sfz_Value v;
        assert(sfz_product_value(names[j], SF_FILE, &v) && v.present);
        records[j].path = names[j];
        records[j].evidence.product = v.value;
        if (!state)
            assert(!remove(names[j]));
        else if (state == 2)
            put(names[j], 2);
    }
    const char *path = "db/history.sf3";
    assert(sfz_save_records(path, &(sfz_History){0}, records, 2, NULL));
    SF_Report report = sf_build(&(SF_Config){.state = "db"}, (SF_Request){.mode = SF_CLEAN});
    assert(report.result == SF_EXECUTED || report.result == SF_ERROR);
    if (report.result == SF_ERROR)
        assert(!remove(path));
    else
        assert(remove(path) && errno == ENOENT);
    return consume("z") + 4 * consume("a") + 16 * (report.result == SF_ERROR);
}

static void le32(unsigned char *p, unsigned v) {
    for (unsigned i = 0; i < 4; i++)
        p[i] = (unsigned char)(v >> (8 * i));
}

static unsigned inflight_case(unsigned n) {
    static const char *const lists[8][3] = {
        {NULL}, {"a"}, {"a", "z"}, {"a", "m", "z"}, {"a", "a"}, {"z", "a"},
        {"a", "m", "m"}, {"a", "z", "m"}};
    static const unsigned counts[8] = {0, 1, 2, 3, 2, 2, 3, 3};
    static char long_path[65538];
    unsigned flags = n / 8, pattern = n % 8;
    const char *paths[4] = {0};
    unsigned np = counts[pattern];
    for (unsigned j = 0; j < np; j++)
        paths[j] = lists[pattern][j];
    if (flags & 8) {
        if (!np)
            np = 1;
        paths[0] = "a/../b";
    }
    if (flags & 64) {
        memset(long_path, 'a', 65537);
        long_path[65537] = 0;
        if (!np)
            np = 1;
        paths[np - 1] = long_path;
    }
    unsigned header_count = np;
    if (flags & 16)
        header_count = np + 1;
    if (flags & 32)
        header_count = 1000001u; /* SFZ_MAX + 1; the header undefines the macro */
    size_t body_len = 12;
    for (unsigned j = 0; j < np; j++)
        body_len += 4 + strlen(paths[j]);
    unsigned char *body = calloc(1, body_len + 32);
    assert(body);
    memcpy(body, "SF3I\001\0\0\0", 8);
    le32(body + 8, header_count);
    size_t at = 12;
    for (unsigned j = 0; j < np; j++) {
        unsigned len = (unsigned)strlen(paths[j]);
        le32(body + at, len);
        at += 4;
        memcpy(body + at, paths[j], len);
        at += len;
    }
    assert(at == body_len);
    if (flags & 1)
        body[0] ^= 1;
    sf_priv_Hash hash = sf_priv_hash_init();
    sf_priv_hash_add(&hash, body, body_len);
    SF_Digest digest;
    sf_priv_hash_end(&hash, digest.bytes);
    if (flags & 2)
        digest.bytes[0] ^= 1;
    assert(sf_remove_tree("inflight_journal"));
    assert(sf_mkdirs("inflight_journal"));
    FILE *file = fopen("inflight_journal/inflight.sf3", "wb");
    assert(file);
    size_t digest_len = (flags & 4) ? 31 : 32;
    assert(fwrite(body, 1, body_len, file) == body_len);
    assert(fwrite(digest.bytes, 1, digest_len, file) == digest_len);
    assert(!fclose(file));
    sfz_Claims claims = {0};
    bool ok = sfz_claims_load("inflight_journal", &claims);
    bool valid = !flags && pattern >= 1 && pattern <= 3;
    assert(ok == valid);
    unsigned result = 0;
    if (ok) {
        assert(claims.names.n == counts[pattern]);
        for (unsigned j = 0; j < claims.names.n; j++)
            assert(!strcmp(claims.names.v[j], lists[pattern][j]));
        result = 1 + (unsigned)claims.names.n;
    }
    sfz_claims_free(&claims);
    assert(sf_remove_tree("inflight_journal"));
    free(body);
    return result;
}

static unsigned inflight_clean_case(unsigned n) {
    static const char *const sorted[] = {"a", "m", "z"};
    sfz_Claims claims = {0};
    sfz_History history = {0};
    unsigned claim_mask = n % 8, history_mask = (n / 8) % 8;
    history.rows = calloc(3, sizeof *history.rows);
    assert(history.rows);
    claims.names.v = calloc(3, sizeof *claims.names.v);
    assert(claims.names.v);
    for (unsigned i = 0; i < 3; i++)
        if (claim_mask & (1u << i)) {
            char *path = sfz_dup(sorted[i]);
            claims.names.v[claims.names.n] = path;
            assert(sfz_insert(&claims.index, path, claims.names.n));
            claims.names.n++;
        }
    for (unsigned i = 0; i < 3; i++)
        if (history_mask & (1u << i))
            assert(sfz_insert(&history.index, sorted[i], i));
    bool ok = sfz_claims_cleanable(&claims, &history);
    sfz_claims_free(&claims);
    sfz_history_free(&history);
    return ok ? 1 : 0;
}

static unsigned inflight_want_case(unsigned n) {
    Fixture f = {0};
    SF_Task tasks[3] = {0};
    const char *targets[4] = {0};
    const unsigned order[] = {1, 2, 0};
    unsigned mask = n == 0 ? 7 : n % 8, wanted = 0;
    for (unsigned j = 0; j < 3; j++)
        tasks[j] = (SF_Task){.output = names[j], .argv = cmd};
    for (unsigned j = 0; j < 3; j++)
        if (mask & (1u << j))
            targets[wanted++] = names[j];
    assert(prepare(&f, tasks, 3, targets));
    assert(sf_remove_tree("inflight_want_state"));
    assert(sf_mkdirs("inflight_want_state"));
    assert(sfz_claims_save("inflight_want_state", &f.g));
    sfz_Claims claims = {0};
    assert(sfz_claims_load("inflight_want_state", &claims));
    unsigned count = 0;
    for (unsigned j = 0; j < 3; j++)
        if (mask & (1u << order[j])) {
            assert(count < claims.names.n);
            assert(!strcmp(claims.names.v[count], names[order[j]]));
            count++;
        }
    assert(count == claims.names.n);
    sfz_claims_free(&claims);
    assert(sf_remove_tree("inflight_want_state"));
    release(&f);
    return 1 + count;
}

static unsigned quarantine_case(unsigned n) {
    return (unsigned)sfz_manifest_action(bit(n, 0), bit(n, 1), bit(n, 2));
}

static unsigned later_case(unsigned n) {
    struct timespec a = {.tv_sec = (time_t)((int)(n % 4) - 1),
                         .tv_nsec = (long)((int)((n / 4) % 4) - 1)};
    struct timespec b = {.tv_sec = (time_t)((int)((n / 16) % 4) - 1),
                         .tv_nsec = (long)((int)((n / 64) % 4) - 1)};
    return sfz_later(a, b) ? 1 : 0;
}

static unsigned host_case(unsigned n) {
    const char *part[] = {"", "a", "-", " ", "9", "@", "/", ":"};
    char host[3];
    snprintf(host, sizeof host, "%s%s", part[n % 8], part[n / 8 % 8]);
    const char *args[] = {bit(n, 7) ? "-tool" : "tool", "{out}", NULL};
    SF_Task t = {.argv = args,
                 .policy.execution = {.host = host, .identity = bit(n, 6) ? "sdk" : NULL}};
    return sfz_host(host) + 2 * sfz_recipe(&t, 1, &(SF_Request){0}, 0, NULL);
}
static unsigned release_case(unsigned n) {
    Fixture f = {0};
    SF_Task task = {.output = "z", .argv = cmd};
    assert(prepare(&f, &task, 1, NULL));
    sfz_Job job = {.ticket = bit(n, 0) ? sfz_dup("ticket") : NULL,
                   .dep = sfz_dup("dep"),
                   .stages = calloc(1, sizeof(char *))};
    assert(job.stages);
    job.stages[0] = sfz_dup("stage");
    if (bit(n, 1))
        put("ticket", 1);
    if (bit(n, 2))
        put("stage", 1);
    if (bit(n, 3))
        put("dep", 1);
    bool confirmed = sfz_confirmed(&job);
    sfz_release_job(&f.g, &job);
    release(&f);
    return confirmed + 2 * consume("stage") + 4 * consume("dep") + 8 * consume("ticket");
}

typedef struct {
    unsigned flags;
    bool finished, accepted, cancelled, committed;
} Trace;

static bool cancelled(void *user) {
    return ((Trace *)user)->cancelled;
}
static void inject(void *user, const SF_Event *e) {
    Trace *t = user;
    if (e->kind == SF_EV_FINISH) {
        t->finished = true;
        if (bit(t->flags, 0))
            put("input", 1);
        if (bit(t->flags, 1))
            put("z", 1);
        if (bit(t->flags, 2))
            put("a", 1);
    } else if (e->kind == SF_EV_ACCEPT) {
        t->accepted = true;
    } else if (e->kind == SF_EV_COMMIT) {
        t->committed = true;
    }
    /* The last event before the commit barrier depends on the mode. */
    if (e->kind == SF_EV_ACCEPT || (bit(t->flags, 5) && e->kind == SF_EV_FINISH)) {
        t->cancelled = bit(t->flags, 3);
        if (bit(t->flags, 4)) {
            assert(sf_mkdirs("state/pending"));
            put("state/pending/ticket-ABC123", 1);
        }
    }
}

/* Run the public API in a fresh state. The helper is this same executable,
   so the test needs neither a shell nor platform-specific copy commands. */
static unsigned session(unsigned n, const char *self) {
    SF_Task task = pair_task;
    task.inputs = SF_ARGS("input");
    task.argv = SF_ARGS(self, "generate", "{out}", "{out:1}");
    SF_Config cfg = {.state = "state", .tasks = &task, .count = 1, .environment = SF_ARGS("PATH")};
    SF_Request initial = {0};
    put("input", 1);
    assert(sf_build(&cfg, initial).commits == 1);
    assert(sf_build(&cfg, initial).reused == 1);
    SF_Certificate *proof = NULL;
    assert(sf_certify(&cfg, initial, &proof) == SF_REUSED);
    assert(sf_certificate_save(proof, "proof.sf3c"));
    sf_certificate_free(proof);
    assert(sf_certificate_load("proof.sf3c", &proof));
    sfz_Value before, after;
    const char *history_path = "state/history.sf3";
    assert(sfz_product_value(history_path, SF_FILE, &before) && before.present);
    put("input", 2);
    Trace trace = {.flags = n};
    SF_Request request = {
        .observer = {inject, &trace}, .cancelled = cancelled, .user = &trace, .fast = bit(n, 5)};
    SF_Report result = sf_build(&cfg, request);
    assert(trace.finished && result.started == 1 && result.commits == trace.committed);
    assert(result.result == (trace.committed ? SF_EXECUTED : SF_ERROR));
    assert(sfz_product_value(history_path, SF_FILE, &after) && after.present);
    bool changed = !sfz_equal(before.value, after.value);
    sfz_History saved = {0};
    assert(sfz_load(history_path, &saved) && saved.count == 2);
    bool provisional = saved.rows[0].provisional;
    assert(saved.rows[1].provisional == provisional);
    sfz_history_free(&saved);
    assert(sf_remove_tree("state"));
    put("input", 1);
    SF_Result checked = sf_check_certificate(&cfg, initial, proof);
    assert(checked == SF_REUSED || checked == SF_PENDING);
    assert(sfz_dirs("state", false) == SF_PENDING);
    sf_certificate_free(proof);
    assert(!remove("proof.sf3c") && !remove("input"));
    return trace.accepted + 2 * trace.committed + 4 * changed + 8 * (checked == SF_REUSED) +
           16 * consume("z") + 64 * consume("a") + 256 * provisional;
}

#include "composition.inc"

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "parity")) {
        put(argv[3], 2 - read_byte(argv[2]) % 2);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "join")) {
        put(argv[4], read_byte(argv[2]) == read_byte(argv[3]) ? 1 : 2);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "generate")) {
        FILE *f = fopen("input", "rb");
        assert(f);
        int v = fgetc(f);
        assert(v != EOF && !fclose(f));
        put(argv[2], (unsigned)v);
        put(argv[3], (unsigned)v);
        return 0;
    }
    if (argc != 2 || strcmp(argv[1], "--disposable"))
        return 2;
    /* Never reuse a directory that might contain somebody else's files. */
    if (sf_priv_mkdir("cases") || !sf_chdir("cases"))
        return 2;
    char family[32];
    unsigned n;
    while (scanf("%31s%u", family, &n) == 2) {
        unsigned v;
        if (!strcmp(family, "kernel"))
            v = kernel(n);
        else if (!strcmp(family, "graph"))
            v = graph_or_plan(n, false);
        else if (!strcmp(family, "plan"))
            v = graph_or_plan(n, true);
        else if (!strcmp(family, "projection"))
            v = projection(n);
        else if (!strcmp(family, "worker"))
            v = worker(n);
        else if (!strcmp(family, "publication"))
            v = publication(n);
        else if (!strcmp(family, "cache"))
            v = cache(n);
        else if (!strcmp(family, "scope"))
            v = scope(n);
        else if (!strcmp(family, "history"))
            v = history(n);
        else if (!strcmp(family, "claim"))
            v = claim(n);
        else if (!strcmp(family, "diagnosis"))
            v = diagnosis(n, 2);
        else if (!strcmp(family, "group"))
            v = diagnosis(n, 4);
        else if (!strcmp(family, "impact"))
            v = impact_case(n);
        else if (!strcmp(family, "native"))
            v = native_case(n);
        else if (!strcmp(family, "trace"))
            v = trace_case(n, argv[0]);
        else if (!strcmp(family, "wire"))
            v = wire_case(n);
        else if (!strcmp(family, "clean"))
            v = clean(n);
        else if (!strcmp(family, "inflight"))
            v = inflight_case(n);
        else if (!strcmp(family, "inflight_clean"))
            v = inflight_clean_case(n);
        else if (!strcmp(family, "inflight_want"))
            v = inflight_want_case(n);
        else if (!strcmp(family, "quarantine"))
            v = quarantine_case(n);
        else if (!strcmp(family, "later"))
            v = later_case(n);
        else if (!strcmp(family, "session"))
            v = session(n, argv[0]);
        else if (!strcmp(family, "release"))
            v = release_case(n);
        else if (!strcmp(family, "host"))
            v = host_case(n);
        else
            return 2;
        printf("%s %u %u\n", family, n, v);
    }
    return ferror(stdin) || ferror(stdout) || !feof(stdin);
}
