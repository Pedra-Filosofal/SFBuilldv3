/* Run in a fresh temporary directory via tests/run.py --scale. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#define ROOT "src/third_party/shared/include/sdkx"
enum { TASKS = 1500, COMMON = 1023 };
static void file(const char *name) {
    FILE *f = fopen(name, "wb");
    assert(f);
    assert(fputc('a', f) != EOF);
    assert(!fclose(f));
}
static int task(const char *id, const char *out, const char *dep) {
    FILE *f = fopen(out, "wb"), *d = fopen(dep, "wb");
    if (!f || !d)
        return 1;
    fputs("sf:", d);
    for (int i = 0; i <= COMMON; i++) {
        char path[128];
        if (i == COMMON)
            snprintf(path, sizeof path, ROOT "/u%s", id);
        else
            snprintf(path, sizeof path, ROOT "/h%d", i);
        FILE *h = fopen(path, "rb");
        if (!h)
            return 1;
        int ch = fgetc(h);
        fclose(h);
        if (ch == EOF || fputc(ch, f) == EOF || fprintf(d, " %s", path) < 0)
            return 1;
    }
    return fclose(f) || fclose(d);
}
typedef struct {
    char path[96], id[32];
    const char *args[5];
} Unit;
int main(int argc, char **argv) {
    if (argc == 4)
        return task(argv[1], argv[2], argv[3]);
    assert(sf_mkdirs(ROOT));
    Unit *u = calloc(TASKS, sizeof *u);
    SF_Task *tasks = calloc(TASKS, sizeof *tasks);
    assert(u && tasks);
    for (int i = 0; i < COMMON; i++) {
        char name[128];
        snprintf(name, sizeof name, ROOT "/h%d", i);
        file(name);
    }
    for (int i = 0; i < TASKS; i++) {
        char name[128];
        snprintf(name, sizeof name, ROOT "/u%d", i);
        file(name);
        snprintf(u[i].id, sizeof u[i].id, "%d", i);
        snprintf(u[i].path, sizeof u[i].path, "out/f%d", i);
        u[i].args[0] = argv[0];
        u[i].args[1] = u[i].id;
        u[i].args[2] = "{out}";
        u[i].args[3] = "{dep}";
        tasks[i] =
            (SF_Task){.output = u[i].path, .argv = u[i].args, .policy = {.discovery = SF_DEP_GNU}};
    }
    SF_Config c = {.state = "state", .roots = SF_ARGS("src"), .tasks = tasks, .count = TASKS};
    SF_Request r = {.jobs = 6};
    SF_Report a = sf_build(&c, r);
    assert(a.result == SF_EXECUTED && a.started == TASKS && a.commits == 1);
    struct stat st;
    assert(!stat("state/history.sf3", &st) && st.st_size < 8 * 1024 * 1024);
    for (int i = 0; i < 2; i++) {
        SF_Report b = sf_build(&c, r);
        assert(b.result == SF_REUSED && b.reused == TASKS && !b.started && !b.commits);
    }
    printf("scale: %d tasks x %d dependencies | %llu bytes | 2 no-ops OK\n", TASKS, COMMON + 1,
           (unsigned long long)st.st_size);
    SF_Certificate *proof = NULL;
    assert(sf_certify(&c, r, &proof) == SF_REUSED);
    assert(sf_certificate_save(proof, "scale.sf3c"));
    sf_certificate_free(proof);
    assert(!stat("scale.sf3c", &st) && st.st_size < 8 * 1024 * 1024);
    assert(sf_certificate_load("scale.sf3c", &proof));
    assert(sf_check_certificate(&c, r, proof) == SF_REUSED);
    assert(!remove(ROOT "/h0"));
    assert(sf_check_certificate(&c, r, proof) == SF_PENDING);
    sf_certificate_free(proof);
    printf("scale certificate: %llu bytes | valid then stale OK\n", (unsigned long long)st.st_size);
    free(u);
    free(tasks);
    return 0;
}
