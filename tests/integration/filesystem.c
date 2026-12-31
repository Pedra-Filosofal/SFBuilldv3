/* Filesystem edge cases in an isolated workspace. The executable is also its
   own copy tool: `<self> copy <input> <output>`. */
#define _XOPEN_SOURCE 700
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#endif
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#ifdef _WIN32
static wchar_t *wide_path(const char *path) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    assert(n > 0);
    wchar_t *w = malloc((size_t)n * sizeof *w);
    assert(w);
    assert(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, n) == n);
    return w;
}
static FILE *open_rb(const char *path) {
    wchar_t *w = wide_path(path);
    FILE *f = _wfopen(w, L"rb");
    free(w);
    return f;
}
static FILE *open_wb(const char *path) {
    wchar_t *w = wide_path(path);
    FILE *f = _wfopen(w, L"wb");
    free(w);
    return f;
}
static char *from_wide(const wchar_t *text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    assert(n > 0);
    char *out = malloc((size_t)n);
    assert(out);
    assert(WideCharToMultiByte(CP_UTF8, 0, text, -1, out, n, NULL, NULL) == n);
    return out;
}
static bool path_exists(const char *path) {
    wchar_t *w = wide_path(path);
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}
static void set_time(const char *path, time_t t) {
    wchar_t *w = wide_path(path);
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(h != INVALID_HANDLE_VALUE);
    FILETIME ft;
    ULARGE_INTEGER u;
    u.QuadPart = ((uint64_t)t + 11644473600ULL) * 10000000ULL;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    assert(SetFileTime(h, NULL, &ft, &ft));
    assert(CloseHandle(h));
    free(w);
}
static HANDLE hold_input(const char *path) {
    wchar_t *w = wide_path(path);
    HANDLE h = CreateFileW(w, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}
static void release_input(HANDLE h) {
    assert(CloseHandle(h));
}
#else
static FILE *open_rb(const char *path) {
    return fopen(path, "rb");
}
static FILE *open_wb(const char *path) {
    return fopen(path, "wb");
}
static bool path_exists(const char *path) {
    struct stat st;
    return !lstat(path, &st);
}
static void set_time(const char *path, time_t t) {
    struct utimbuf stamp = {t, t};
    assert(!utime(path, &stamp));
}
static bool hold_input(const char *path) {
    return !chmod(path, 0);
}
static void release_input(bool held) {
    assert(!held || !chmod("input", 0644));
}
#endif

static void put(const char *path, const char *text) {
    FILE *f = open_wb(path);
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static void expect(const char *path, const char *text) {
    FILE *f = open_rb(path);
    assert(f);
    char buf[256] = {0};
    size_t n = strlen(text);
    assert(n < sizeof buf && fread(buf, 1, sizeof buf - 1, f) == n && !strcmp(buf, text));
    assert(!fclose(f));
}
static void copy(const char *in, const char *out) {
    FILE *a = open_rb(in), *b = open_wb(out);
    assert(a && b);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, a)) > 0)
        assert(fwrite(buf, 1, n, b) == n);
    assert(!ferror(a) && !fclose(a) && !fclose(b));
}
#ifdef _WIN32
/* The MSVC/MinGW startup converts argv to the ANSI code page. Read the wide
   command line directly so the copy tool receives UTF-8 paths from SFBuild.
   Test paths contain no embedded quotes or escaped quotes. */
static void copy_tool(void) {
    wchar_t tokens[4][1024];
    const wchar_t *p = GetCommandLineW();
    assert(p);
    int n = 0;
    while (*p && n < 4) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        bool quoted = *p == '"';
        if (quoted)
            p++;
        size_t len = 0;
        while (*p && (quoted ? *p != '"' : *p != ' ' && *p != '\t')) {
            assert(len + 1 < sizeof tokens[n] / sizeof tokens[n][0]);
            tokens[n][len++] = *p++;
        }
        if (quoted && *p == '"')
            p++;
        tokens[n][len] = 0;
        n++;
    }
    assert(n == 4 && !wcscmp(tokens[1], L"copy"));
    char *in = from_wide(tokens[2]), *out = from_wide(tokens[3]);
    copy(in, out);
    free(in);
    free(out);
}
static bool make_reparse(const char *link, const char *target, bool junction) {
    char command[1024];
    snprintf(command, sizeof command, "cmd /c mklink %s \"%s\" \"%s\" >NUL 2>&1",
             junction ? "/J" : "", link, target);
    return system(command) == 0 && path_exists(link);
}
static void remove_junction(const char *link) {
    char command[256];
    snprintf(command, sizeof command, "cmd /c rmdir \"%s\" >NUL 2>&1", link);
    (void)system(command);
}
static bool deny_read(const char *path) {
    char command[512];
    snprintf(command, sizeof command, "icacls \"%s\" /grant \"%%USERNAME%%:(F)\" >NUL 2>&1", path);
    if (system(command) != 0)
        return false;
    snprintf(command, sizeof command, "icacls \"%s\" /deny \"%%USERNAME%%:(RD)\" >NUL 2>&1", path);
    if (system(command) != 0)
        return false;
    FILE *f = open_rb(path);
    if (f) {
        fclose(f);
        return false;
    }
    return true;
}
static bool restore_read(const char *path) {
    char command[512];
    snprintf(command, sizeof command, "icacls \"%s\" /remove:d \"%%USERNAME%%\" >NUL 2>&1", path);
    for (int attempt = 0; attempt < 50; attempt++) {
        int status = system(command);
        if (status == 0) {
            FILE *f = open_rb(path);
            if (f) {
                fclose(f);
                return true;
            }
        }
        Sleep(20);
    }
    return false;
}
#endif
static SF_Report run_copy(const char *self, const char *out, const char *in, const char *state) {
    SF_Task task = {.output = out,
                    .inputs = SF_ARGS(in),
                    .argv = SF_ARGS(self, "copy", in, "{out}")};
    SF_Config cfg = {.state = state,
                     .tasks = &task,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    return sf_build(&cfg, (SF_Request){.jobs = 1});
}
typedef struct {
    bool seen;
    SF_Diagnostic diagnostic;
    char message[256];
} Seen;
static void observe(void *user, const SF_Event *event) {
    Seen *seen = user;
    if (event->kind == SF_EV_ERROR && !seen->seen) {
        seen->seen = true;
        seen->diagnostic = event->diagnostic;
        snprintf(seen->message, sizeof seen->message, "%s", event->message ? event->message : "");
    }
}
#ifdef _WIN32
static Seen refused(const char *self, const char *out, const char *state, SF_Diagnostic kind,
                    const char *fragment) {
    Seen seen = {0};
    SF_Task task = {.output = out,
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS(self, "copy", "input", "{out}")};
    SF_Config cfg = {.state = state,
                     .tasks = &task,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Request request = {.jobs = 1, .observer = {observe, &seen}};
    SF_Report report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR && seen.seen && seen.diagnostic == kind);
    assert(strstr(seen.message, fragment));
    return seen;
}
#endif

static void unicode(const char *self) {
    assert(sf_mkdirs("unicode") && sf_chdir("unicode"));
    assert(sf_mkdirs("entrada com espaço"));
    const char *in = "entrada com espaço/arquivo-é-漢字.txt";
    const char *out = "saída/resultado-日本.txt";
    put(in, "conteúdo");
    SF_Report report = run_copy(self, out, in, "state");
    assert(report.result == SF_EXECUTED && report.started == 1 && report.commits == 1);
    expect(out, "conteúdo");
    put(in, "editado");
    report = run_copy(self, out, in, "state");
    assert(report.result == SF_EXECUTED && report.started == 1);
    expect(out, "editado");
    report = run_copy(self, out, in, "state");
    assert(report.result == SF_REUSED && !report.started && !report.commits);
    puts("Filesystem: Unicode, spaces and nested input/output paths OK");
}

static void timestamps(const char *self) {
    assert(sf_mkdirs("timestamps") && sf_chdir("timestamps"));
    put("input", "aaaa");
    assert(run_copy(self, "out", "input", "state").result == SF_EXECUTED);
    set_time("input", 1000000000);
    assert(run_copy(self, "out", "input", "state").result == SF_REUSED);
    expect("out", "aaaa");
    put("input", "bbbb");
    set_time("input", 1000000000);
    SF_Report report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_EXECUTED && report.started == 1 && report.commits == 1);
    expect("out", "bbbb");
    puts("Filesystem: restored mtime with changed content still rebuilds OK");
}

static void long_paths(const char *self) {
    assert(sf_mkdirs("long") && sf_chdir("long"));
    char in[800] = "entrada", out[800] = "saida";
    for (int i = 0; i < 12; i++) {
        strcat(in, "/xxxxxxxxxxxxxxxxxxxx");
        strcat(out, "/yyyyyyyyyyyyyyyyyyyy");
    }
    strcat(in, "/dado.txt");
    strcat(out, "/resultado.txt");
    assert(strlen(in) > 260 && strlen(out) > 260);
    char parent[800];
    snprintf(parent, sizeof parent, "%s", in);
    char *slash = strrchr(parent, '/');
    assert(slash);
    *slash = 0;
    if (!sf_mkdirs(parent)) {
        puts("Filesystem: long paths skipped (filesystem refuses >260)");
        return;
    }
    put(in, "long");
    SF_Report report = run_copy(self, out, in, "state");
    assert(report.result == SF_EXECUTED && report.started == 1);
    expect(out, "long");
    report = run_copy(self, out, in, "state");
    assert(report.result == SF_REUSED && !report.started && !report.commits);
    puts("Filesystem: paths longer than 260 bytes build, publish and reuse OK");
}

static void locked(const char *self) {
    assert(sf_mkdirs("locked") && sf_chdir("locked"));
    put("input", "data");
    assert(run_copy(self, "out", "input", "state").result == SF_EXECUTED);
    expect("out", "data");
#ifdef _WIN32
    assert(!remove("out"));
    HANDLE handle = hold_input("input");
    if (!handle) {
        puts("Filesystem: locked input skipped (cannot hold a sharing lock)");
        return;
    }
    Seen seen = {0};
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS(self, "copy", "input", "{out}")};
    SF_Config cfg = {.state = "state",
                     .tasks = &task,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1, .observer = {observe, &seen}});
    assert(report.result == SF_ERROR && seen.seen);
    release_input(handle);
#else
    if (geteuid() == 0) {
        puts("Filesystem: unreadable input skipped (running as root)");
        return;
    }
    assert(!remove("out"));
    bool held = hold_input("input");
    assert(held);
    Seen seen = {0};
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("input"),
                    .argv = SF_ARGS(self, "copy", "input", "{out}")};
    SF_Config cfg = {.state = "state",
                     .tasks = &task,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1, .observer = {observe, &seen}});
    assert(report.result == SF_ERROR && seen.seen);
    release_input(held);
#endif
    report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_EXECUTED && report.started == 1);
    expect("out", "data");
    puts("Filesystem: blocked/unreadable input fails cleanly and recovers OK");
}

#ifndef _WIN32
static void hardlinks(const char *self) {
    assert(sf_mkdirs("hardlinks") && sf_chdir("hardlinks"));
    put("src", "one");
    assert(!link("src", "alias"));
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("src"),
                    .argv = SF_ARGS(self, "copy", "src", "{out}")};
    SF_Config cfg = {.state = "state", .tasks = &task, .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Request request = {.jobs = 1};
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    expect("out", "one");
    struct stat a, b;
    assert(!stat("src", &a) && !stat("out", &b) && a.st_ino != b.st_ino);
    put("alias", "two");
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    expect("out", "two");
    assert(!link("out", "keep"));
    put("src", "three");
    SF_Report report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR);
    expect("out", "two");
    expect("keep", "two");
    assert(!remove("keep"));
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    expect("out", "three");
    assert(!link("out", "keep"));
    request.mode = SF_CLEAN;
    report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR && path_exists("out") && path_exists("keep"));
    assert(!remove("keep"));
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    assert(!path_exists("out"));
    puts("Filesystem: hardlink inputs rebuild; an external product link changes observed identity "
         "and blocks build/clean until unlinked OK");
}

static void readonly_dir(const char *self) {
    assert(sf_mkdirs("readonly-dir") && sf_chdir("readonly-dir"));
    if (geteuid() == 0) {
        puts("Filesystem: read-only directory skipped (running as root)");
        return;
    }
    assert(sf_mkdirs("in") && sf_mkdirs("products"));
    put("in/data", "one");
    SF_Task task = {.output = "products/out",
                    .inputs = SF_ARGS("in/data"),
                    .argv = SF_ARGS(self, "copy", "in/data", "{out}")};
    SF_Config cfg = {.state = "state", .tasks = &task, .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Request request = {.jobs = 1};
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    expect("products/out", "one");
    assert(!chmod("products", 0555));
    SF_Report report = sf_build(&cfg, request);
    assert(report.result == SF_REUSED && !report.started);
    put("in/data", "two");
    report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR);
    expect("products/out", "one");
    assert(!chmod("products", 0755));
    assert(sf_build(&cfg, request).result == SF_EXECUTED);
    expect("products/out", "two");
    assert(!chmod("products", 0555));
    request.mode = SF_CLEAN;
    report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR && path_exists("products/out"));
    assert(!chmod("products", 0755));
    report = sf_build(&cfg, request);
    assert(report.result == SF_EXECUTED && !path_exists("products/out"));
    puts("Filesystem: read-only product directory refuses writes/clean and recovers OK");
}

#ifdef __APPLE__
static void normalization(const char *self) {
    assert(sf_mkdirs("normalization") && sf_chdir("normalization"));
    const char *nfc = "caf\xc3\xa9";
    const char *nfd = "cafe\xcc\x81";
    put(nfc, "value");
    if (path_exists(nfd)) {
        SF_Report report = run_copy(self, "out", nfd, "state");
        assert(report.result == SF_EXECUTED);
        expect("out", "value");
        put(nfc, "changed");
        report = run_copy(self, "out", nfd, "state");
        assert(report.result == SF_EXECUTED);
        expect("out", "changed");
        puts("Filesystem: NFC/NFD aliases are one filesystem object and rebuild correctly OK");
    } else {
        put(nfd, "other");
        assert(run_copy(self, "out-a", nfc, "state-a").result == SF_EXECUTED);
        assert(run_copy(self, "out-b", nfd, "state-b").result == SF_EXECUTED);
        expect("out-a", "value");
        expect("out-b", "other");
        puts("Filesystem: NFC and NFD are distinct files on this volume OK");
    }
}
#endif

static void special(const char *self) {
    assert(sf_mkdirs("special") && sf_chdir("special"));
    put("real", "regular");
    assert(!symlink("real", "link"));
    Seen seen = {0};
    SF_Task task = {.output = "out",
                    .inputs = SF_ARGS("link"),
                    .argv = SF_ARGS(self, "copy", "link", "{out}")};
    SF_Config cfg = {.state = "state",
                     .tasks = &task,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1, .observer = {observe, &seen}});
    assert(report.result == SF_ERROR && seen.seen);
    assert(!path_exists("out"));
    assert(!remove("link"));
    assert(!mkfifo("pipe", 0600));
    task.inputs = SF_ARGS("pipe");
    task.argv = SF_ARGS(self, "copy", "pipe", "{out}");
    report = sf_build(&cfg, (SF_Request){.jobs = 1});
    assert(report.result == SF_ERROR && !path_exists("out"));
    assert(!remove("pipe"));
    task.inputs = SF_ARGS("real");
    task.argv = SF_ARGS(self, "copy", "real", "{out}");
    report = sf_build(&cfg, (SF_Request){.jobs = 1});
    assert(report.result == SF_EXECUTED);
    expect("out", "regular");
    puts("Filesystem: symlink and FIFO inputs are refused without blocking OK");
}
#else
static void reparse(const char *self) {
    assert(sf_mkdirs("reparse") && sf_chdir("reparse"));
    assert(sf_mkdirs("target"));
    put("target/file.txt", "junction");
    if (!make_reparse("junction", "target", true)) {
        puts("Filesystem: junction cases skipped (cannot create junction)");
        return;
    }
    SF_Report report = run_copy(self, "out", "junction", "state");
    assert(report.result == SF_ERROR && !path_exists("out"));
    report = run_copy(self, "out", "junction/file.txt", "state");
    assert(report.result == SF_EXECUTED && report.started == 1);
    expect("out", "junction");
    put("target/file.txt", "junction-edited");
    report = run_copy(self, "out", "junction/file.txt", "state");
    assert(report.result == SF_EXECUTED && report.started == 1);
    expect("out", "junction-edited");
    put("real", "symlink");
    if (make_reparse("file-link", "real", false)) {
        report = run_copy(self, "linked", "file-link", "link-state");
        assert(report.result == SF_ERROR && !path_exists("linked"));
        assert(!remove("file-link"));
        puts("Filesystem: junction/symlink inputs refused; path through junction follows OS OK");
    } else {
        puts("Filesystem: junction input refused; file symlink skipped (no privilege)");
    }
    remove_junction("junction");
}

static void case_collision(const char *self) {
    assert(sf_mkdirs("case") && sf_chdir("case"));
    put("one", "1");
    put("two", "2");
    SF_Task tasks[] = {
        {.output = "Out/a",
         .inputs = SF_ARGS("one"),
         .argv = SF_ARGS(self, "copy", "one", "{out}")},
        {.output = "out/A",
         .inputs = SF_ARGS("two"),
         .argv = SF_ARGS(self, "copy", "two", "{out}")}};
    SF_Config cfg = {.state = "db", .tasks = tasks, .count = 2, .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1});
    assert(report.result == SF_ERROR && !path_exists("Out/a") && !path_exists("db/history.sf3"));
    puts("Filesystem: case-only product collision is rejected at acceptance, not committed OK");
}

static void windows_ads_unc(const char *self) {
    assert(sf_mkdirs("ads") && sf_chdir("ads"));
    put("input", "data");
    const char *ads[] = {"out:stream", "out/a:stream", "out/stream:extra"};
    for (size_t i = 0; i < sizeof ads / sizeof *ads; i++)
        (void)refused(self, ads[i], "state", SF_DIAG_DECLARATION, "canonical relative path");
    SF_Task input_ads = {.output = "out",
                         .inputs = SF_ARGS("input:stream"),
                         .argv = SF_ARGS(self, "copy", "input:stream", "{out}")};
    SF_Config cfg = {.state = "db", .tasks = &input_ads, .count = 1,
                     .environment = SF_ARGS("PATH")};
    assert(sf_build(&cfg, (SF_Request){.jobs = 1}).result == SF_ERROR);
    assert(!path_exists("out"));
    cfg.state = "db:stream";
    assert(sf_build(&cfg, (SF_Request){.jobs = 1}).result == SF_ERROR);
    const char *unc = "\\\\server\\share\\out";
    (void)refused(self, unc, "state", SF_DIAG_DECLARATION, "canonical relative path");
    SF_Task valid = {.output = "out",
                     .inputs = SF_ARGS("input"),
                     .argv = SF_ARGS(self, "copy", "input", "{out}")};
    cfg = (SF_Config){.state = "\\\\server\\share\\state", .tasks = &valid, .count = 1,
                      .environment = SF_ARGS("PATH")};
    assert(sf_build(&cfg, (SF_Request){.jobs = 1}).result == SF_ERROR);
    assert(!path_exists("out"));
    cfg = (SF_Config){.state = "db", .tasks = &valid, .count = 1, .environment = SF_ARGS("PATH")};
    assert(sf_build(&cfg, (SF_Request){.jobs = 1}).result == SF_EXECUTED);
    expect("out", "data");
    wchar_t *w = wide_path("out:hidden");
    HANDLE stream = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    assert(stream != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    assert(WriteFile(stream, "side", 4, &written, NULL) && written == 4 && CloseHandle(stream));
    SF_Report report = run_copy(self, "out", "input", "db");
    assert(report.result == SF_REUSED && !report.started);
    expect("out", "data");
    put("input", "changed");
    report = run_copy(self, "out", "input", "db");
    assert(report.result == SF_EXECUTED);
    expect("out", "changed");
    puts("Filesystem: ADS inputs/outputs/state and UNC paths refused; base file ignores ADS OK");
}

static void locked_products(const char *self) {
    assert(sf_mkdirs("locked-products") && sf_chdir("locked-products"));
    put("input", "one");
    assert(run_copy(self, "out", "input", "state").result == SF_EXECUTED);
    put("input", "two");
    wchar_t *w = wide_path("out");
    assert(SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY));
    SF_Report report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_ERROR);
    expect("out", "one");
    assert(SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL));
    free(w);
    report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_EXECUTED);
    expect("out", "two");
    put("input", "three");
    w = wide_path("out");
    HANDLE hold = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    assert(hold != INVALID_HANDLE_VALUE);
    report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_ERROR);
    expect("out", "two");
    assert(CloseHandle(hold));
    report = run_copy(self, "out", "input", "state");
    assert(report.result == SF_EXECUTED);
    expect("out", "three");
    put("secret", "classified");
    assert(run_copy(self, "acl-out", "secret", "acl-state").result == SF_EXECUTED);
    if (!deny_read("secret")) {
        puts("Filesystem: read-only/locked outputs fail cleanly; ACL case skipped");
        return;
    }
    report = run_copy(self, "acl-out2", "secret", "acl-state");
    assert(report.result == SF_ERROR && !path_exists("acl-out2"));
    assert(restore_read("secret"));
    report = run_copy(self, "acl-out2", "secret", "acl-state");
    assert(report.result == SF_EXECUTED);
    expect("acl-out2", "classified");
    puts("Filesystem: read-only, share-locked and ACL-denied access fail cleanly and recover OK");
}

static void short_alias(const char *self) {
    assert(sf_mkdirs("short") && sf_chdir("short"));
    put("longfilename.txt", "first");
    wchar_t *w = wide_path("longfilename.txt");
    wchar_t shortw[4096];
    DWORD n = GetShortPathNameW(w, shortw, 4096);
    free(w);
    if (!n || n >= 4096) {
        puts("Filesystem: 8.3 alias skipped (no short name)");
        return;
    }
    char *full = from_wide(shortw);
    const char *name = strrchr(full, '\\');
    name = name ? name + 1 : full;
    if (!strcmp(name, "longfilename.txt")) {
        free(full);
        puts("Filesystem: 8.3 alias skipped (short names disabled)");
        return;
    }
    char alias[128];
    assert(strlen(name) < sizeof alias);
    strcpy(alias, name);
    free(full);
    SF_Report report = run_copy(self, "out", alias, "state");
    assert(report.result == SF_EXECUTED);
    expect("out", "first");
    put("longfilename.txt", "second");
    report = run_copy(self, "out", alias, "state");
    assert(report.result == SF_EXECUTED);
    expect("out", "second");
    puts("Filesystem: 8.3 alias resolves to the same observed input OK");
}

static void windows_paths(const char *self) {
    assert(sf_mkdirs("windows") && sf_chdir("windows"));
    put("input", "data");
    const char *bad[] = {"out./escape", "out /escape", "out/a.", "out/sub /x", "CON", "NUL",
                         "AUX", "PRN", "out/COM1", "LPT9", "aux.txt", "out/NUL.log", "CLOCK$",
                         "state./escape"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        (void)refused(self, bad[i], "state", SF_DIAG_DECLARATION, "canonical relative path");
    assert(!path_exists("state/escape"));
    Seen seen = {0};
    SF_Task valid = {.output = "out",
                     .inputs = SF_ARGS("input"),
                     .argv = SF_ARGS(self, "copy", "input", "{out}")};
    SF_Config cfg = {.state = "state.",
                     .tasks = &valid,
                     .count = 1,
                     .environment = SF_ARGS("PATH")};
    SF_Report report = sf_build(&cfg, (SF_Request){.jobs = 1, .observer = {observe, &seen}});
    assert(report.result == SF_ERROR && seen.seen && seen.diagnostic == SF_DIAG_DECLARATION);
    assert(strstr(seen.message, "canonical relative directory"));
    assert(!path_exists("state"));
    char *cwd = sf_cwd(), *alias = sf_path_join(cwd, "cache.");
    assert(cwd && alias);
    seen = (Seen){0};
    cfg.state = "state";
    cfg.environment = SF_ARGS("PATH");
    SF_Request request = {.jobs = 1,
                          .observer = {observe, &seen},
                          .shared = {.directory = alias, .scope = "alias"}};
    report = sf_build(&cfg, request);
    assert(report.result == SF_ERROR && seen.seen && seen.diagnostic == SF_DIAG_CACHE);
    assert(!path_exists("cache"));
    free(cwd);
    free(alias);
    report = run_copy(self, "out/a..b", "input", "state");
    assert(report.result == SF_EXECUTED);
    expect("out/a..b", "data");
    puts("Filesystem: Windows dot/space aliases, reserved names, state and cache aliases OK");
}
#endif

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "copy")) {
#ifdef _WIN32
        copy_tool();
#else
        copy(argv[2], argv[3]);
#endif
        return 0;
    }
    assert(argc == 1);
    char *self = sf_executable_path(argv[0]);
    assert(self);
    unicode(self);
    assert(sf_chdir(".."));
    timestamps(self);
    assert(sf_chdir(".."));
    long_paths(self);
    assert(sf_chdir(".."));
    locked(self);
    assert(sf_chdir(".."));
#ifdef _WIN32
    windows_paths(self);
    assert(sf_chdir(".."));
    reparse(self);
    assert(sf_chdir(".."));
    case_collision(self);
    assert(sf_chdir(".."));
    windows_ads_unc(self);
    assert(sf_chdir(".."));
    locked_products(self);
    assert(sf_chdir(".."));
    short_alias(self);
#else
    special(self);
    assert(sf_chdir(".."));
    hardlinks(self);
    assert(sf_chdir(".."));
    readonly_dir(self);
#ifdef __APPLE__
    assert(sf_chdir(".."));
    normalization(self);
#endif
#endif
    free(self);
    puts("Filesystem edge cases OK");
    return 0;
}
