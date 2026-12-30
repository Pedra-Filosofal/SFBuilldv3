/* Private driver for bench/run.py. Every variant uses the SAME worker binary,
   declarations and absolute workspace so action keys are comparable. */
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#include <inttypes.h>
#ifdef _WIN32
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#define ROOT "src/sdk/include"
enum { EXPLICIT = 16, HEADERS = 48 };
static double now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER counter, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart * 1000 / frequency.QuadPart;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        exit(2);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
#endif
}

static uint64_t peak(void) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pm;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm))
        exit(2);
    return pm.PeakWorkingSetSize;
#else
#ifdef __linux__
    /* ru_maxrss can inherit the launcher high water mark across exec. */
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    uint64_t kib;
    if (f) {
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "VmHWM: %" SCNu64, &kib) == 1) {
                fclose(f);
                return kib * 1024;
            }
        fclose(f);
    }
#endif
    struct rusage r;
    if (getrusage(RUSAGE_SELF, &r))
        exit(2);
#ifdef __APPLE__
    return r.ru_maxrss;
#else
    return (uint64_t)r.ru_maxrss * 1024;
#endif
#endif
}

static int64_t read_bytes(void) {
#ifdef _WIN32
    IO_COUNTERS io;
    if (GetProcessIoCounters(GetCurrentProcess(), &io))
        return (int64_t)io.ReadTransferCount;
#elif defined(__linux__)
    FILE *f = fopen("/proc/self/io", "r");
    if (f) {
        int64_t count;
        int ok = fscanf(f, "rchar: %" SCNd64, &count);
        fclose(f);
        if (ok == 1)
            return count;
    }
#endif
    return -1;
}

static void header_path(char *path, unsigned i) {
    snprintf(path, 80, ROOT "/h%02u", i);
}

/* The result is the exact concatenation of the source and 48 headers. */
static int emit(const char *source, const char *out, const char *dep) {
    FILE *f = fopen(out, "wb"), *d = fopen(dep, "wb");
    if (!f || !d || fputs("sf:", d) < 0)
        return 1;
    for (unsigned i = 0; i <= HEADERS; i++) {
        char name[80];
        header_path(name, i);
        const char *path = i ? name : source;
        FILE *h = fopen(path, "rb");
        if (!h || fprintf(d, " %s", path) < 0)
            return 1;
        unsigned char buf[8192];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, h)) != 0)
            if (fwrite(buf, 1, n, f) != n)
                return 1;
        if (ferror(h) || fclose(h))
            return 1;
    }
    return fclose(f) || fclose(d);
}

typedef struct {
    char source[80], path[80];
    const char *args[6], *inputs[EXPLICIT + 2];
} Unit;

static void event(void *user, const SF_Event *e) {
    (void)user;
    /* Only enabled for the sequential differential oracle. */
    printf("%d %zu %d %s %s", e->kind, e->task, e->code, e->path ? e->path : "-",
           e->message ? e->message : "-");
    if (e->explanation)
        printf(" %d %s", e->explanation->coordinate, e->explanation->path);
    puts("");
}

int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "emit"))
        return emit(argv[2], argv[3], argv[4]);
    if (argc != 6)
        return 2;
    const char *worker = argv[1], *mode = argv[2];
    unsigned n = (unsigned)atoi(argv[3]);
    bool trace = !strcmp(argv[4], "trace");
    if (!n || n > 100000)
        return 2;
    Unit *units = calloc(n, sizeof *units);
    SF_Task *tasks = calloc(n, sizeof *tasks);
    if (!units || !tasks)
        return 2;
    char headers[EXPLICIT][80];
    for (unsigned i = 0; i < EXPLICIT; i++)
        header_path(headers[i], i + 1);
    for (unsigned i = 0; i < n; i++) {
        Unit *u = &units[i];
        snprintf(u->source, sizeof u->source, "src/unit%u", i);
        snprintf(u->path, sizeof u->path, "out/unit%u", i);
        u->inputs[0] = u->source;
        for (unsigned h = 0; h < EXPLICIT; h++)
            u->inputs[h + 1] = headers[h];
        u->args[0] = worker;
        u->args[1] = "emit";
        u->args[2] = u->source;
        u->args[3] = "{out}";
        u->args[4] = "{dep}";
        tasks[i] = (SF_Task){.output = u->path,
                             .inputs = u->inputs,
                             .argv = u->args,
                             .policy = {.discovery = SF_DEP_GNU}};
    }
    SF_Config cfg = {.state = "state",
                     .tasks = tasks,
                     .count = n,
                     .roots = SF_ARGS("src"),
                     .environment = SF_ARGS("PATH")};
    SF_Request req = {.jobs = trace ? 1 : (size_t)atoi(argv[5]),
                      .explain = trace,
                      .observer = {trace ? event : NULL, NULL}};
    const char *partial[] = {"out/unit0", NULL};
    if (!strcmp(mode, "fast"))
        req.fast = true;
    else if (!strcmp(mode, "plan"))
        req.mode = SF_PLAN;
    else if (!strcmp(mode, "cache"))
        req.cache = true;
    else if (!strcmp(mode, "partial"))
        req.targets = partial;
    else if (strcmp(mode, "normal"))
        return 2;
    int64_t before = read_bytes();
    double start = now_ms();
    SF_Report r = sf_build(&cfg, req);
    double ms = now_ms() - start;
    int64_t after = read_bytes();
    printf("{\"search\":%d,\"reduction\":%d,\"ms\":%.6f,\"rss\":%" PRIu64 ",\"read\":%" PRId64
           ",\"result\":%d,\"started\":%zu,\"reused\":%zu,"
           "\"restored\":%zu,\"pending\":%zu,\"commits\":%zu}\n",
           (int)SF_BUILD_SEARCH_MASK, (int)SF_BUILD_REDUCTION_MASK, ms, peak(),
           before < 0 || after < 0 ? (int64_t)-1 : after - before, r.result, r.started, r.reused,
           r.restored, r.pending, r.commits);
    free(tasks);
    free(units);
    return 0;
}
