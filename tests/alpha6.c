/* Certificate and cause integration. Run in an isolated directory. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
static void put(const char *p, const char *text) {
    FILE *f = fopen(p, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
typedef struct {
    size_t visits, events;
    bool reject, mutate, expect_block, equivalent;
    SF_Diagnostic error;
} Trace;
static void observe(void *user, const SF_Event *e) {
    Trace *tr = user;
    if (e->kind == SF_EV_ERROR) {
        assert(e->diagnostic != SF_DIAG_NONE);
        tr->error = e->diagnostic;
    }
    if (e->kind == SF_EV_EXPLAIN) {
        const SF_Explanation *d = e->explanation;
        assert(d && d->task == e->task);
        tr->events++;
        if (d->task == 1 && d->reason == SF_MATCH && d->producer == 2) {
            assert(d->coordinate == SF_COORD_PRODUCER);
            tr->equivalent = true;
        }
    }
    if (tr->mutate && e->kind == SF_EV_PLAN) {
        put("x", "during observation");
        tr->mutate = false;
    }
}
static bool visit(void *user, const SF_Provenance *p) {
    Trace *tr = user;
    tr->visits++;
    assert(p->historical && p->origin == SF_ORIGIN_LOCAL);
    assert(p->explanation->task == p->task);
    if (tr->reject)
        return false;
    if (tr->expect_block) {
        assert(!p->predicted_current);
        assert(p->explanation->root_task == 2 && p->explanation->root_coordinate == SF_COORD_INPUT);
        assert(!strcmp(p->explanation->root_path, "x"));
        if (p->task != 2) {
            assert(p->explanation->coordinate == SF_COORD_PRODUCER &&
                   p->action_equal == SF_UNKNOWN);
            assert(p->result_equal == SF_UNKNOWN);
        } else {
            assert(p->action_equal == SF_FALSE && p->result_equal == SF_TRUE);
            assert(p->explanation->projection == SF_CONTENT);
            assert(p->explanation->has_old && p->explanation->has_new);
        }
    } else {
        assert(p->predicted_current && p->action_equal == SF_TRUE && p->result_equal == SF_TRUE);
        if (p->slot)
            assert(p->kind == SF_TREE && !strcmp(p->path, "tree"));
    }
    return true;
}
static void audit(void) {
    put("x", "first");
    SF_Output pair[] = {{"object", SF_FILE}, {"tree", SF_TREE}};
    SF_Projection proj[] = {SF_CONTENT};
    SF_Task t[] = {
        {.output = "last", .inputs = SF_ARGS("middle"), .argv = SF_ARGS("cp", "middle", "{out}")},
        {.output = "middle", .inputs = SF_ARGS("object"), .argv = SF_ARGS("cp", "object", "{out}")},
        {.outputs = pair,
         .output_count = 2,
         .inputs = SF_ARGS("x"),
         .projections = proj,
         .projection_count = 1,
         .argv = SF_ARGS("sh", "-ec", "cat x > \"$1\"; mkdir \"$2\"; cat x > \"$2/file\"", "gen",
                         "{out}", "{out:1}")},
        {.output = "retired", .argv = SF_ARGS("touch", "{out}")}};
    SF_Config cfg = {.tasks = t, .count = 4, .state = "db", .environment = SF_ARGS("PATH")};
    Trace tr = {0};
    SF_Request r = {.observer = {observe, &tr}, .explain = true, .cache = true};
    SF_Certificate *proof = NULL, *other = NULL;
    assert(sf_certify(&cfg, r, &proof) == SF_PENDING && !proof && access("db", F_OK));
    assert(sf_build(&cfg, r).started == 4);
    cfg.count = 3;
    assert(sf_certify(&cfg, r, &proof) == SF_REUSED && proof);
    assert(sf_check_certificate(&cfg, r, proof) == SF_REUSED);
    assert(sf_certificate_save(proof, "good.sf3c") && sf_certificate_save(proof, "good.sf3c"));
    assert(!sf_certificate_save(proof, "tree/file") &&
           !sf_certificate_save(proof, "db/history.sf3"));
    assert(!sf_certificate_load("db/history.sf3", &other) && !other);
    assert(sf_certificate_load("good.sf3c", &other));
    assert(sf_check_certificate(&cfg, r, other) == SF_REUSED);
    cfg.count = 4;
    assert(sf_check_certificate(&cfg, r, other) == SF_PENDING);
    cfg.count = 3;
    r.targets = SF_ARGS("middle");
    SF_Certificate *bad = other;
    assert(sf_certify(&cfg, r, &bad) == SF_ERROR && !bad);
    assert(sf_check_certificate(&cfg, r, proof) == SF_ERROR);
    r.targets = NULL;
    SF_Request q = {.mode = SF_PLAN, .provenance = visit, .provenance_user = &tr};
    assert(sf_build(&cfg, q).reused == 3 && tr.visits == 4);
    tr = (Trace){.reject = true};
    q.keep_going = true;
    assert(sf_build(&cfg, q).result == SF_ERROR && tr.visits == 1);
    q.mode = SF_BUILD;
    assert(sf_build(&cfg, q).result == SF_ERROR);
    q.mode = SF_PLAN;
    put("x", "second");
    tr = (Trace){.expect_block = true};
    assert(sf_build(&cfg, q).pending == 3 && tr.visits == 4);
    assert(sf_check_certificate(&cfg, r, proof) == SF_PENDING);
    assert(!remove("x"));
    assert(sf_check_certificate(&cfg, r, proof) == SF_PENDING);
    put("x", "first");
    assert(!chmod("x", 0700));
    assert(sf_check_certificate(&cfg, r, proof) == SF_REUSED);
    put("tree/file", "altered");
    assert(sf_check_certificate(&cfg, r, proof) == SF_PENDING);
    tr = (Trace){0};
    SF_Report rep = sf_build(&cfg, r);
    assert(rep.started == 1 && rep.reused == 2 && tr.equivalent);
    assert(!remove("last"));
    assert(sf_check_certificate(&cfg, r, other) == SF_PENDING && access("last", F_OK));
    assert(sf_build(&cfg, r).restored == 1);
    assert(sf_mkdirs("db/pending"));
    put("db/pending/ticket-ABC123", "");
    assert(sf_check_certificate(&cfg, r, proof) == SF_ERROR && tr.error == SF_DIAG_REMOTE);
    assert(!remove("db/pending/ticket-ABC123"));
    tr = (Trace){.mutate = true};
    assert(sf_check_certificate(&cfg, r, other) == SF_ERROR && tr.error == SF_DIAG_ACCEPTANCE);
    put("x", "first");
    t[2].policy.always_run = true;
    assert(sf_check_certificate(&cfg, r, proof) == SF_PENDING);
    assert(sf_certify(&cfg, r, &bad) == SF_PENDING && !bad);
    t[2].policy.always_run = false;
    assert(sf_remove_tree("db"));
    assert(sf_check_certificate(&cfg, r, other) == SF_REUSED && access("db", F_OK));
    assert(sf_certify(&cfg, r, &bad) == SF_PENDING && !bad);
    assert(!sf_certificate_load("missing", &bad) && !bad);
    sf_certificate_free(other);
    sf_certificate_free(proof);
    sf_certificate_free(NULL);
    puts("Certificates: cold, subsets, retired outputs, trees, projected inputs, missing state, "
         "E1, guard, visitor stop and cause chains OK");
}
int main(void) {
    audit();
    return 0;
}
