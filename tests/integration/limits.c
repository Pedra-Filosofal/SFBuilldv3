/* Numeric and operating-system limits at the public build boundary. */
#define _XOPEN_SOURCE 700
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer) || __has_feature(thread_sanitizer)
#define SF_LIMITS_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_MEMORY__) || defined(__SANITIZE_THREAD__)
#ifndef SF_LIMITS_SANITIZED
#define SF_LIMITS_SANITIZED 1
#endif
#endif

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static void expect(const char *path, const char *text) {
    FILE *f = fopen(path, "rb");
    assert(f);
    char buf[256] = {0};
    size_t n = strlen(text);
    assert(n < sizeof buf && fread(buf, 1, sizeof buf - 1, f) == n && !strcmp(buf, text));
    assert(!fclose(f));
}
static bool exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}
static void copy(const char *in, const char *out) {
    FILE *a = fopen(in, "rb"), *b = fopen(out, "wb");
    assert(a && b);
    int c;
    while ((c = fgetc(a)) != EOF)
        assert(fputc(c, b) != EOF);
    assert(!ferror(a) && !fclose(a) && !fclose(b));
}
static SF_Report copy_build(const char *self, const char *state, const char *extra_env) {
    const char *environment[] = {"PATH", "SF3_BOUND", "SF3_HUGE", NULL};
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS(self, "copy", "input", "{out}")};
    SF_Config cfg = {.state = state,
                     .tasks = &task,
                     .count = 1,
                     .environment = extra_env ? environment : SF_ARGS("PATH")};
    return sf_build(&cfg, (SF_Request){.jobs = 1});
}
static void read_tail(const char *path, char *buf, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        buf[0] = 0;
        return;
    }
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = 0;
    fclose(f);
}
static int limit_child(const char *self, const char *text) {
    size_t limit = (size_t)strtoull(text, NULL, 10);
#ifdef _WIN32
    /* Allocate the command argument before applying the limit so the test
       observes the engine's allocation failure, not our own. */
    const size_t huge_size = 32u * 1024u * 1024u;
    char *huge = malloc(huge_size + 1);
    assert(huge);
    memset(huge, 'x', huge_size);
    huge[huge_size] = 0;
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (!job) {
        fprintf(stderr, "cannot set limit: job\n");
        return 97;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    memset(&info, 0, sizeof info);
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    info.ProcessMemoryLimit = limit;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info) ||
        !AssignProcessToJobObject(job, GetCurrentProcess())) {
        fprintf(stderr, "cannot set limit: %lu\n", (unsigned long)GetLastError());
        return 97;
    }
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS(self, "copy", "input", "{out}", huge)};
    SF_Config cfg = {.state = "state", .tasks = &task, .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1});
    free(huge);
    return report.result == SF_ERROR ? 1 : 0;
#else
    /* POSIX passes argv directly to exec, so a large argument only proves
       E2BIG. Let the engine allocate a large graph instead: preallocate its
       input description, then allow only one MiB of address space for all
       engine allocations. */
    const size_t count = 100000;
    SF_Task *tasks = calloc(count, sizeof *tasks);
    char **names = calloc(count, sizeof *names);
    assert(tasks && names);
    for (size_t i = 0; i < count; i++) {
        names[i] = malloc(32);
        assert(names[i]);
        snprintf(names[i], 32, "t/%zu", i);
    }
    const char *inputs[] = {"input", NULL};
    const char *argv[] = {self, "copy", "input", "{out}", NULL};
    for (size_t i = 0; i < count; i++)
        tasks[i] = (SF_Task){.output = names[i], .inputs = inputs, .argv = argv};
    rlim_t target = (rlim_t)limit;
#ifdef __linux__
    FILE *statm = fopen("/proc/self/statm", "rb");
    unsigned long long pages = 0;
    if (statm) {
        if (fscanf(statm, "%llu", &pages) != 1)
            pages = 0;
        fclose(statm);
    }
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages && page_size > 0)
        target = (rlim_t)pages * (rlim_t)page_size + (1u << 20);
#endif
    struct rlimit r = {target, target};
    if (setrlimit(RLIMIT_AS, &r)) {
        fprintf(stderr, "cannot set limit: %s\n", strerror(errno));
        return 97;
    }
    SF_Config cfg = {.state = "state", .tasks = tasks, .count = count,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1, .targets = SF_ARGS("t/0")});
    for (size_t i = 0; i < count; i++)
        free(names[i]);
    free(names);
    free(tasks);
    return report.result == SF_ERROR ? 1 : 0;
#endif
}
static void huge_argv(const char *self) {
    assert(sf_mkdirs("huge-argv") && sf_chdir("huge-argv"));
    put("input", "data");
    const size_t size = 4u * 1024u * 1024u;
    char *huge = malloc(size + 1);
    assert(huge);
    memset(huge, 'x', size);
    huge[size] = 0;
    const char *argv[] = {self, "copy", "input", huge, "{out}", NULL};
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = argv};
    SF_Config cfg = {.state = "state", .tasks = &task, .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1});
    assert(report.result == SF_ERROR && !exists("out"));
    free(huge);
    report = copy_build(self, "state", NULL);
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    puts("Limits: oversized argv fails cleanly before publication and recovers OK");
}
static void environment_limits(const char *self) {
    assert(sf_mkdirs("environment") && sf_chdir("environment"));
    put("input", "data");
    char *huge = malloc((1u << 20) + 2);
    assert(huge);
#ifdef _WIN32
    memset(huge, 'x', 40000);
    huge[1] = 0;
    assert(sf_env_set("SF3_BOUND", huge));
    size_t low = 1, high = 0;
    const size_t cap = 1u << 20;
    for (size_t probe = 2; probe <= cap; probe <<= 1) {
        memset(huge, 'x', probe);
        huge[probe] = 0;
        if (!sf_env_set("SF3_BOUND", huge)) {
            high = probe;
            break;
        }
        low = probe;
    }
    if (!high) {
        assert(sf_env_set("SF3_BOUND", ""));
        puts("Limits: Windows environment API accepts values up to 1 MiB; upper boundary "
             "skipped");
        return;
    }
    while (low + 1 < high) {
        size_t mid = low + (high - low) / 2;
        memset(huge, 'x', mid);
        huge[mid] = 0;
        if (sf_env_set("SF3_BOUND", huge))
            low = mid;
        else
            high = mid;
    }
    size_t max_ok = low;
    assert(max_ok >= 64 && max_ok + 1 <= cap);
    memset(huge, 'x', max_ok + 1);
    huge[max_ok + 1] = 0;
    assert(!sf_env_set("SF3_BOUND", huge));
    assert(sf_env_set("SF3_BOUND", ""));
    const size_t observed = 64;
    assert(max_ok >= observed);
    printf("Limits: Windows environment API maximum is %zu characters\n", max_ok);
    memset(huge, 'x', observed);
    huge[observed] = 0;
    assert(sf_env_set("SF3_BOUND", huge));
    SF_Report report = copy_build(self, "state", "bound");
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    assert(sf_env_set("SF3_BOUND", ""));
    report = copy_build(self, "state", NULL);
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    printf("Limits: Windows environment variable boundary (%zu accepted, %zu refused; %zu "
           "observed by a build) OK\n", max_ok, max_ok + 1, observed);
#else
    const size_t size = 4u * 1024u * 1024u;
    free(huge);
    huge = malloc(size + 1);
    assert(huge);
    memset(huge, 'x', size);
    huge[size] = 0;
    assert(sf_env_set("SF3_HUGE", huge));
    SF_Report report = copy_build(self, "state", "huge");
    assert(report.result == SF_ERROR && !exists("out"));
    assert(sf_env_set("SF3_HUGE", ""));
    free(huge);
    report = copy_build(self, "state", NULL);
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    puts("Limits: oversized environment fails cleanly before publication and recovers OK");
#endif
}
static void checkpoint_limits(const char *self) {
    assert(sf_mkdirs("checkpoints") && sf_chdir("checkpoints"));
    put("input", "data");
    const size_t limit = 64u * 1024u * 1024u;
    const char *states[] = {"over", "exact"};
    for (size_t i = 0; i < 2; i++) {
        char dir[256], path[512];
        snprintf(dir, sizeof dir, "%s", states[i]);
        assert(sf_mkdirs(dir));
        snprintf(path, sizeof path, "%s/history.sf3", dir);
        FILE *f = fopen(path, "wb");
        assert(f);
        if (i == 0) {
            assert(!fseek(f, (long)limit, SEEK_SET) && fputc(0, f) != EOF);
        } else {
            assert(!fseek(f, (long)(limit - 1), SEEK_SET) && fputc(0, f) != EOF);
        }
        assert(!fclose(f));
        SF_Report report = copy_build(self, dir, NULL);
        assert(report.result == SF_ERROR && !exists("out"));
        FILE *check = fopen(path, "rb");
        assert(check && !fseek(check, 0, SEEK_END));
        long long size = (long long)ftell(check);
        assert(size == (long long)(i ? limit : limit + 1));
        fclose(check);
    }
    for (unsigned n = 1000000; n <= 1000001; n++) {
        char dir[64], path[128];
        snprintf(dir, sizeof dir, "count-%u", n);
        assert(sf_mkdirs(dir));
        snprintf(path, sizeof path, "%s/history.sf3", dir);
        unsigned char bytes[52] = {0};
        memcpy(bytes, "SF3H\001\0\0\0", 8);
        bytes[8] = (unsigned char)n;
        bytes[9] = (unsigned char)(n >> 8);
        bytes[10] = (unsigned char)(n >> 16);
        bytes[11] = (unsigned char)(n >> 24);
        FILE *f = fopen(path, "wb");
        assert(f && fwrite(bytes, 1, sizeof bytes, f) == sizeof bytes && !fclose(f));
        SF_Report report = copy_build(self, dir, NULL);
        assert(report.result == SF_ERROR && !exists("out"));
    }
    SF_Report report = copy_build(self, "ok", NULL);
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    puts("Limits: 64 MiB checkpoint boundary and 1,000,000-count boundary are rejected safely OK");
}
static void memory_limit(const char *self) {
    assert(sf_mkdirs("memory-limit") && sf_chdir("memory-limit"));
#ifdef SF_LIMITS_SANITIZED
    puts("Limits: external memory limit skipped under sanitizer");
    return;
#endif
#ifdef __APPLE__
    puts("Limits: external memory limit skipped on macOS (RLIMIT_AS is not reliable there)");
    return;
#endif
    static const size_t limits[] = {64u << 20};
    bool observed = false, skipped = false;
    for (size_t i = 0; i < sizeof limits / sizeof *limits && !observed; i++) {
        char dir[64];
        snprintf(dir, sizeof dir, "attempt-%zu", i);
        assert(sf_mkdirs(dir) && sf_chdir(dir));
        put("input", "data");
        char text[32];
        snprintf(text, sizeof text, "%zu", limits[i]);
        char *argv[] = {(char *)self, "limit", text, NULL};
        SF_Command command = {.argv = argv, .out = "limit-out", .err = "limit-log"};
        SF_Process process = {0};
        assert(sf_process_start(&command, &process));
        int code = -1;
        assert(sf_process_wait(&process, &code));
        char log[4096];
        read_tail("limit-log", log, sizeof log);
        if (strstr(log, "cannot set limit")) {
            skipped = true;
            assert(sf_chdir(".."));
            continue;
        }
        if (code == 0) {
            assert(exists("out"));
            assert(sf_chdir(".."));
            continue;
        }
        if (code == 1 && strstr(log, "out of memory")) {
            observed = true;
            SF_Report report = copy_build(self, "state", NULL);
            assert(report.result == SF_EXECUTED);
            expect("out", "data");
            report = copy_build(self, "state", NULL);
            assert(report.result == SF_REUSED && !report.started);
            assert(sf_chdir(".."));
            break;
        }
        fprintf(stderr, "memory limit %zu exited %d: %s\n", limits[i], code, log);
        assert(false);
    }
    if (skipped && !observed) {
        puts("Limits: external memory limit skipped (cannot assign Job Object or setrlimit)");
        return;
    }
    assert(observed);
    puts("Limits: external Job Object/RLIMIT_AS OOM is fatal and the next build recovers OK");
}
#ifndef _WIN32
static void emfile(const char *self) {
    assert(sf_mkdirs("emfile") && sf_chdir("emfile"));
#ifdef SF_LIMITS_SANITIZED
    puts("Limits: EMFILE skipped under sanitizer");
    return;
#endif
    put("input", "data");
    struct rlimit old;
    assert(!getrlimit(RLIMIT_NOFILE, &old));
    if (old.rlim_cur <= 4) {
        puts("Limits: EMFILE skipped (RLIMIT_NOFILE is already very low)");
        return;
    }
    struct rlimit low = old;
    low.rlim_cur = 4;
    if (setrlimit(RLIMIT_NOFILE, &low)) {
        puts("Limits: EMFILE skipped (cannot lower RLIMIT_NOFILE)");
        return;
    }
    SF_Report report = copy_build(self, "state", NULL);
    assert(!setrlimit(RLIMIT_NOFILE, &old));
    assert(report.result == SF_ERROR && !exists("out"));
    report = copy_build(self, "state", NULL);
    assert(report.result == SF_EXECUTED);
    expect("out", "data");
    puts("Limits: EMFILE at a low descriptor limit fails cleanly and recovers OK");
}
#endif

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "copy")) {
        copy(argv[2], argv[3]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "limit"))
        return limit_child(argv[0], argv[2]);
    assert(argc == 1);
    setvbuf(stdout, NULL, _IONBF, 0);
    char *self = sf_executable_path(argv[0]);
    assert(self);
    huge_argv(self);
    assert(sf_chdir(".."));
    environment_limits(self);
    assert(sf_chdir(".."));
    checkpoint_limits(self);
    assert(sf_chdir(".."));
    memory_limit(self);
    assert(sf_chdir(".."));
#ifndef _WIN32
    emfile(self);
    assert(sf_chdir(".."));
#endif
    free(self);
    puts("Limits edge cases OK");
    return 0;
}
