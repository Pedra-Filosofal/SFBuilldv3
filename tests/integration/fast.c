/* Run in an isolated workspace. This executable doubles as a task tool. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

static void put(const char *path, int value) {
    FILE *f = fopen(path, "wb");
    assert(f && fputc(value, f) != EOF && !fclose(f));
}
static int get(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    int value = fgetc(f);
    assert(value != EOF && !fclose(f));
    return value;
}
static void edit(void *user, const SF_Event *event) {
    (void)user;
    if (event->kind == SF_EV_FINISH)
        put("input", 'b');
    assert(event->kind != SF_EV_ACCEPT);
}

int main(int argc, char **argv) {
    if (argc == 4) {
        int value = get(argv[2]);
        /* Simulate an editor changing the file and undoing the change while
           the command reads it. Both observations outside that window agree. */
        if (value == 'x' && !remove("simulate-edit")) {
            put(argv[2], '!');
            put(argv[3], get(argv[2]));
            put(argv[2], value);
        } else
            put(argv[3], value);
        return 0;
    }
    assert(argc == 1);
    SF_Task tasks[] = {
        {.output = "out",
         .inputs = SF_ARGS("input"),
         .argv = SF_ARGS(argv[0], "copy", "input", "{out}")},
        {.output = "stable",
         .inputs = SF_ARGS("other"),
         .argv = SF_ARGS(argv[0], "copy", "other", "{out}")},
    };
    SF_Config cfg = {.state = "db", .tasks = tasks, .count = 2, .environment = SF_ARGS("PATH")};
    SF_Request normal = {0}, fast = {.fast = true};
    SF_Certificate *proof = NULL;
    put("input", 'a');
    put("other", 's');
    assert(sf_build(&cfg, (SF_Request){.fast = true, .mode = SF_VERIFY}).result == SF_ERROR);
    assert(sf_build(&cfg, (SF_Request){.fast = true, .cache = true}).result == SF_ERROR);
    assert(sf_certify(&cfg, fast, &proof) == SF_ERROR && !proof);

    /* A real edit between publication and commit. The next fast E0 sees it. */
    normal.targets = SF_ARGS("stable");
    assert(sf_build(&cfg, normal).started == 1);
    fast.observer.emit = edit;
    SF_Report r = sf_build(&cfg, fast);
    assert(r.started == 1 && r.reused == 1 && r.commits == 1 && get("out") == 'a');
    fast.observer.emit = NULL;
    assert(sf_build(&cfg, fast).started == 1 && get("out") == 'b');
    r = sf_build(&cfg, fast);
    assert(r.reused == 2 && !r.commits);
    assert(sf_build(&cfg, normal).reused == 1);

    /* A partial strict commit must leave a different provisional task alone. */
    put("other", 't');
    assert(sf_build(&cfg, normal).commits == 1);
    normal.targets = NULL;
    assert(sf_certify(&cfg, normal, &proof) == SF_PENDING && !proof);
    r = sf_build(&cfg, normal);
    assert(r.started == 1 && r.reused == 1 && r.commits == 1);
    assert(sf_certify(&cfg, normal, &proof) == SF_REUSED && proof);
    assert(sf_check_certificate(&cfg, fast, proof) == SF_ERROR);
    assert(sf_check_certificate(&cfg, normal, proof) == SF_REUSED);
    sf_certificate_free(proof);

    /* A matching input digest alone must never promote a provisional build. */
    put("input", 'x');
    put("simulate-edit", 1);
    assert(sf_build(&cfg, fast).commits == 1 && get("out") == '!' && get("input") == 'x');
    assert(sf_certify(&cfg, normal, &proof) == SF_PENDING && !proof);
    assert(sf_build(&cfg, normal).started == 1 && get("out") == 'x');

    /* A fast hit during another task's commit must stay provisional. */
    put("other", 'u');
    assert(sf_build(&cfg, fast).started == 1);
    put("input", 'c');
    assert(sf_build(&cfg, fast).started == 1);
    assert(sf_build(&cfg, (SF_Request){.mode = SF_PLAN}).pending == 2);
    assert(sf_build(&cfg, (SF_Request){.mode = SF_CLEAN}).result == SF_EXECUTED);
    puts("Fast mode, mixed history and certificate isolation OK");
    return 0;
}
