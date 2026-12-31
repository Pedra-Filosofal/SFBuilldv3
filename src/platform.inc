#include <time.h>
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <direct.h>
#else
#include <dirent.h>
#include <spawn.h>
#include <sys/wait.h>
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) ||     \
    defined(__OpenBSD__)
#include <sys/file.h>
#endif
#include <unistd.h>
#if defined(__linux__)
#include <poll.h>
#include <sys/syscall.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#include <sys/event.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <sys/auxv.h>
#endif
extern char **environ;
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <wchar.h>
#endif
size_t sf_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors ? info.dwNumberOfProcessors : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (size_t)n : 1;
#endif
}

/* A build recipe is a standalone tool. Allocation failure is fatal. */
static void sf_priv_oom(void) {
    fputs("SF: fatal: out of memory\n", stderr);
    exit(EXIT_FAILURE);
}

static void *sf_priv_mem(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q)
        sf_priv_oom();
    return q;
}

static void *sf_priv_zero(size_t n, size_t size) {
    if (size && n > SIZE_MAX / size)
        sf_priv_oom();
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p)
        sf_priv_oom();
    return p;
}

/* Monotonic storage. Only fixed-size, scope-owned allocations
   belong here. Never realloc a block or individually free a returned pointer.
   The header has fundamental alignment; byte strings need no padding. */
typedef union sfz_Block {
    struct {
        union sfz_Block *next;
        size_t used, capacity;
    } h;
#if defined(_MSC_VER) && !defined(__clang__)
    /* The MSVC C headers do not define max_align_t. */
    _Alignas(MEMORY_ALLOCATION_ALIGNMENT) unsigned char alignment;
#else
    max_align_t alignment;
#endif
} sfz_Block;

static void *sfz_alloc(SF_Arena *a, size_t bytes, size_t alignment) {
    sfz_Block *b = a->head;
    size_t pad = b ? (alignment - b->h.used % alignment) % alignment : 0;
    size_t left = b ? b->h.capacity - b->h.used : 0;
    if (!bytes)
        return NULL;
    if (pad > left || bytes > left - pad) {
        size_t chunk = a->next_size ? a->next_size : 1024;
        size_t capacity = bytes > chunk ? bytes : chunk;
        if (capacity > SIZE_MAX - sizeof *b)
            sf_priv_oom();
        b = sf_priv_mem(NULL, sizeof *b + capacity);
        b->h.used = 0;
        b->h.capacity = capacity;
        /* Oversized arrays do not displace the current small allocation block. */
        if (bytes > chunk && a->head) {
            b->h.next = a->head->h.next;
            a->head->h.next = b;
        } else {
            b->h.next = a->head;
            a->head = b;
            a->next_size = chunk < 4096 ? chunk * 2 : chunk;
        }
        pad = 0;
    }
    unsigned char *p = (unsigned char *)(b + 1) + b->h.used + pad;
    b->h.used += pad + bytes;
    return p;
}
void *sf_arena_alloc(SF_Arena *a, size_t bytes) {
    return sfz_alloc(a, bytes, _Alignof(sfz_Block));
}
void *sf_arena_calloc(SF_Arena *a, size_t count, size_t width) {
    if (!count || !width)
        return NULL;
    if (count > SIZE_MAX / width)
        sf_priv_oom();
    return memset(sf_arena_alloc(a, count * width), 0, count * width);
}
static void sfz_pop_blocks(sfz_Block **link, sfz_Block *stop) {
    while (*link != stop) {
        sfz_Block *b = *link;
        *link = b->h.next;
        free(b);
    }
}
SF_ArenaMark sf_arena_save(SF_Arena *a) {
    sfz_Block *b = a->head;
    if (a->serial == UINT64_MAX)
        sf_priv_oom();
    SF_ArenaMark mark = {a, b, b ? b->h.next : NULL, b ? b->h.used : 0, a->next_size,
                         ++a->serial, a->top};
    a->top = mark.id;
    return mark;
}
bool sf_arena_rewind(SF_Arena *a, SF_ArenaMark mark) {
    if (!a || mark.owner != a || !mark.id || mark.id != a->top)
        return false;
    sfz_pop_blocks(&a->head, mark.head);
    if (mark.head) {
        /* Large blocks inserted just behind the saved head are newer too.
           All older links past the saved successor are immutable. */
        sfz_pop_blocks(&mark.head->h.next, mark.next);
        mark.head->h.used = mark.used;
    }
    a->next_size = mark.next_size;
    a->top = mark.previous;
    return true;
}
void sf_arena_free(SF_Arena *a) {
    sfz_pop_blocks(&a->head, NULL);
    a->next_size = 0;
    a->top = 0;
}
static char *sfz_arena_string(SF_Arena *a, const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    if (n > SIZE_MAX - m - 1)
        sf_priv_oom();
    char *p = sfz_alloc(a, n + m + 1, 1);
    memcpy(p, s, n);
    memcpy(p + n, suffix, m + 1);
    return p;
}
char *sf_arena_strdup(SF_Arena *a, const char *s) {
    return sfz_arena_string(a, s, "");
}
static size_t sfz_len(const char *const *v) {
    size_t n = 0;
    while (v && v[n])
        n++;
    return n;
}
const char *const *sf_arena_args(SF_Arena *a, const char *const *args) {
    size_t n = sfz_len(args);
    const char **v = SF_ARRAY(a, const char *, n + 1);
    for (size_t i = 0; i < n; i++)
        v[i] = sf_arena_strdup(a, args[i]);
    return v;
}

void sf_cmd_extend(SF_Cmd *cmd, const char *const *argv) {
    size_t n = sfz_len(argv);
    if (!n)
        return;
    size_t limit = SIZE_MAX / sizeof *cmd->argv;
    if (n >= limit || cmd->count >= limit - n)
        sf_priv_oom();
    size_t need = cmd->count + n + 1;
    const char **v = cmd->argv;
    if (need > cmd->capacity) {
        size_t cap = cmd->capacity ? cmd->capacity : 4;
        while (cap < need)
            cap = cap > limit / 2 ? need : cap * 2;
        v = cmd->arena ? sfz_alloc(cmd->arena, cap * sizeof *v, _Alignof(const char *))
                       : sf_priv_mem(NULL, cap * sizeof *v);
        if (cmd->count)
            memcpy(v, cmd->argv, cmd->count * sizeof *v);
        cmd->capacity = cap;
    }
    /* Keep the previous vector alive through self-extension. */
    memmove(v + cmd->count, argv, n * sizeof *v);
    if (!cmd->arena && v != cmd->argv)
        free(cmd->argv);
    cmd->argv = v;
    cmd->count += n;
    v[cmd->count] = NULL;
}
void sf_cmd_free(SF_Cmd *cmd) {
    if (!cmd->arena)
        free(cmd->argv);
    *cmd = (SF_Cmd){.arena = cmd->arena};
}
SF_Command sf_cmd_command(const SF_Cmd *cmd) {
    return (SF_Command){.argv = (char *const *)cmd->argv};
}

/* Store: a typed sequence owns storage; its element semantics stay with
   the caller. Capacity is representation, not part of the sequence. */
static void *sf_priv_reserve(void *v, size_t *cap, size_t need, size_t width, size_t initial) {
    if (need <= *cap)
        return v;
    if (!width || need > SIZE_MAX / width)
        sf_priv_oom();
    size_t limit = SIZE_MAX / width;
    size_t n = *cap ? *cap : initial;
    if (n > limit)
        n = limit;
    while (n < need) {
        size_t step = SFZ_COMPACT_VECTOR ? n / 2 + n % 2 : n;
        n = step > limit - n ? limit : n + step;
    }
    v = sf_priv_mem(v, n * width);
    *cap = n;
    return v;
}

static char *sf_priv_owned_path(char *p) {
    if (!p && errno == ENOMEM)
        sf_priv_oom();
    return p;
}

// clang-format off
#define SFZ_PUSH(a,x) do { (a)->v = sf_priv_reserve((a)->v, &(a)->cap, (a)->n+1, sizeof *(a)->v, 8); (a)->v[(a)->n++] = (x); } while (0)
// clang-format on
static char *sfz_slice_in(SF_Arena *arena, const char *p, size_t n) {
    char *s = arena ? sfz_alloc(arena, n + 1, 1) : sf_priv_mem(NULL, n + 1);
    memcpy(s, p, n);
    s[n] = 0;
    return s;
}
static char *sfz_slice(const char *p, size_t n) {
    return sfz_slice_in(NULL, p, n);
}
static char *sfz_dup(const char *p) {
    return sfz_slice(p, strlen(p));
}
static char *sfz_concat(SF_Arena *arena, const char *a, const char *b, bool sep) {
    size_t n = strlen(a), m = strlen(b);
    if (m > SIZE_MAX - n - 2)
        sf_priv_oom();
    size_t size = n + m + sep + 1;
    char *r = arena ? sfz_alloc(arena, size, 1) : sf_priv_mem(NULL, size);
    memcpy(r, a, n);
    if (sep)
        r[n++] = '/';
    memcpy(r + n, b, m + 1);
    return r;
}
static char *sfz_cat(const char *a, const char *b, bool sep) {
    return sfz_concat(NULL, a, b, sep);
}

static void sfz_pause(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
    while (nanosleep(&t, &t) && errno == EINTR) {
    }
#endif
}
static bool sf_priv_exit_error(const char *name, int code) {
    fprintf(stderr, "SF: command %s exited with status %d\n", name, code);
    return false;
}

static char *sf_priv_tool(const char *p);
#ifdef _WIN32
/* Public paths and arguments are UTF-8. Keep short filesystem probes on
   the stack and use the wide Win32 interfaces at the native boundary. */
typedef struct {
    wchar_t buffer[260];
    wchar_t *value;
} sf_priv_Wide;
static bool sf_priv_wide(sf_priv_Wide *w, const char *s) {
    w->value = w->buffer;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w->buffer, 260))
        return true;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (!n) {
        errno = EINVAL;
        return false;
    }
    w->value = sf_priv_mem(NULL, (size_t)n * sizeof *w->value);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w->value, n)) {
        free(w->value);
        w->value = w->buffer;
        errno = EINVAL;
        return false;
    }
    return true;
}
static void sf_priv_wide_free(sf_priv_Wide *w) {
    if (w->value != w->buffer)
        free(w->value);
}
static char *sf_priv_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
    if (!n) {
        errno = EINVAL;
        return NULL;
    }
    char *s = sf_priv_mem(NULL, (size_t)n);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, s, n, NULL, NULL)) {
        free(s);
        errno = EINVAL;
        return NULL;
    }
    return s;
}
static HANDLE sf_priv_create_file(const char *p, DWORD access, DWORD share, DWORD disposition,
                                  DWORD flags) {
    sf_priv_Wide w;
    if (!sf_priv_wide(&w, p)) {
        SetLastError(ERROR_NO_UNICODE_TRANSLATION);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE handle = CreateFileW(w.value, access, share, NULL, disposition, flags, NULL);
    DWORD error = GetLastError();
    sf_priv_wide_free(&w);
    SetLastError(error);
    return handle;
}
typedef HANDLE sf_priv_Stream;
#define SF_BUILD_PRIV_NO_STREAM NULL
static void sf_priv_stream_close(sf_priv_Stream s) {
    if (s)
        CloseHandle(s);
}

static bool sf_priv_pipe(sf_priv_Stream p[2]) {
    return CreatePipe(&p[0], &p[1], NULL, 0) != 0;
}

static sf_priv_Stream sf_priv_redirect(const char *p, bool input, bool append) {
    HANDLE h = sf_priv_create_file(p,
                                   input    ? GENERIC_READ
                                   : append ? FILE_APPEND_DATA
                                            : GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   input    ? OPEN_EXISTING
                                   : append ? OPEN_ALWAYS
                                            : CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

/* Quote argv according to the Windows C runtime parser, including empty
   arguments, embedded quotes and trailing backslashes. No shell involved. */
static char *sf_priv_command_line(char *const *argv) {
    size_t n = 1;
    for (size_t i = 0; argv[i]; i++) {
        size_t k = strlen(argv[i]);
        if (k > (SIZE_MAX - n - 4) / 2)
            return NULL;
        n += 2 * k + 4;
    }
    char *s = sf_priv_mem(NULL, n);
    char *w = s;
    for (size_t i = 0; argv[i]; i++) {
        if (i)
            *w++ = ' ';
        *w++ = '"';
        const char *p = argv[i];
        while (*p) {
            size_t k = 0;
            while (*p == '\\') {
                k++;
                p++;
            }
            size_t m = (*p == '"' || !*p) ? 2 * k : k;
            while (m--)
                *w++ = '\\';
            if (*p == '"')
                *w++ = '\\';
            if (*p)
                *w++ = *p++;
        }
        *w++ = '"';
    }
    *w = 0;
    return s;
}

/* Build children of the historical route receive the effective default
   SOURCE_DATE_EPOCH in their own environment block. The parent's environment
   is never modified, so independent builds on distinct threads do not race. */
static int sf_priv_env_cmp(const void *a, const void *b) {
    const wchar_t *x = *(wchar_t *const *)a, *y = *(wchar_t *const *)b;
    /* The initial '=' in a drive entry (=C:=...) belongs to the key. */
    const wchar_t *xe = wcschr(x + (*x == L'='), L'=');
    const wchar_t *ye = wcschr(y + (*y == L'='), L'=');
    int nx = xe ? (int)(xe - x) : (int)wcslen(x);
    int ny = ye ? (int)(ye - y) : (int)wcslen(y);
    return CompareStringOrdinal(x, nx, y, ny, TRUE) - CSTR_EQUAL;
}
static wchar_t *sf_priv_environment_block(const char *epoch) {
    sf_priv_Wide w;
    if (!sf_priv_wide(&w, epoch))
        return NULL;
    wchar_t *source = GetEnvironmentStringsW();
    if (!source) {
        sf_priv_wide_free(&w);
        return NULL;
    }
    size_t count = 0;
    for (const wchar_t *item = source; *item; item += wcslen(item) + 1)
        count++;
    wchar_t **items = sf_priv_mem(NULL, (count + 1) * sizeof *items);
    size_t n = 0;
    for (const wchar_t *item = source; *item; item += wcslen(item) + 1)
        items[n++] = (wchar_t *)item;
    size_t prefix = wcslen(L"SOURCE_DATE_EPOCH=");
    size_t value_len = wcslen(w.value);
    wchar_t *entry = sf_priv_mem(NULL, (prefix + value_len + 1) * sizeof *entry);
    memcpy(entry, L"SOURCE_DATE_EPOCH=", (prefix + 1) * sizeof *entry);
    memcpy(entry + prefix, w.value, (value_len + 1) * sizeof *entry);
    items[n++] = entry;
    qsort(items, n, sizeof *items, sf_priv_env_cmp);
    size_t total = 1;
    for (size_t i = 0; i < n; i++)
        total += wcslen(items[i]) + 1;
    wchar_t *block = sf_priv_mem(NULL, total * sizeof *block), *at = block;
    for (size_t i = 0; i < n; i++) {
        size_t len = wcslen(items[i]) + 1;
        memcpy(at, items[i], len * sizeof *at);
        at += len;
    }
    *at = 0;
    free(items);
    free(entry);
    FreeEnvironmentStringsW(source);
    sf_priv_wide_free(&w);
    return block;
}

static bool sf_priv_spawn(char *const *argv, sf_priv_Stream in, sf_priv_Stream out,
                          sf_priv_Stream err, SF_Process *p, const char *epoch) {
    char *line = sf_priv_command_line(argv), *exe = sf_priv_tool(argv[0]);
    if (!line || !exe) {
        free(line);
        free(exe);
        return false;
    }
    sf_priv_Wide command, program;
    bool command_ok = sf_priv_wide(&command, line);
    bool program_ok = sf_priv_wide(&program, exe);
    if (!command_ok || !program_ok) {
        sf_priv_wide_free(&command);
        sf_priv_wide_free(&program);
        free(line);
        free(exe);
        return false;
    }
    wchar_t *env_block = epoch ? sf_priv_environment_block(epoch) : NULL;
    if (epoch && !env_block) {
        sf_priv_wide_free(&command);
        sf_priv_wide_free(&program);
        free(line);
        free(exe);
        return false;
    }
    STARTUPINFOEXW si = {0};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    HANDLE src[] = {in, out, err}, dup[3] = {0};
    DWORD ids[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        HANDLE h = src[i] ? src[i] : GetStdHandle(ids[i]);
        bool owned = false;
        if (!h || h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(L"NUL", i ? GENERIC_WRITE : GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            owned = true;
        }
        ok = h != INVALID_HANDLE_VALUE &&
             DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup[i], 0, TRUE,
                             DUPLICATE_SAME_ACCESS);
        if (owned && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
        if (!ok)
            break;
    }
    SIZE_T bytes = 0;
    bool initialized = false;
    PROCESS_INFORMATION pi = {0};
    if (ok) {
        InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
        si.lpAttributeList = sf_priv_mem(NULL, bytes);
        ok = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes);
        initialized = ok;
    }
    if (ok)
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       dup, sizeof dup, NULL, NULL) != 0;
    if (ok) {
        si.StartupInfo.hStdInput = dup[0];
        si.StartupInfo.hStdOutput = dup[1];
        si.StartupInfo.hStdError = dup[2];
        ok = CreateProcessW(program.value, command.value, NULL, NULL, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT |
                                (env_block ? CREATE_UNICODE_ENVIRONMENT : 0),
                            env_block, NULL, &si.StartupInfo, &pi) != 0;
    }
    if (initialized)
        DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(env_block);
    for (int i = 0; i < 3; i++)
        if (dup[i])
            CloseHandle(dup[i]);
    free(line);
    free(exe);
    sf_priv_wide_free(&command);
    sf_priv_wide_free(&program);
    if (ok) {
        CloseHandle(pi.hThread);
        p->handle = (uintptr_t)pi.hProcess;
    } else
        fprintf(stderr, "SF: cannot start %s\n", argv[0]);
    return ok;
}

static bool sf_priv_wait(SF_Process *p, bool block, bool *done, int *code) {
    if (!p || !p->handle || !done || !code)
        return false;
    *done = false;
    HANDLE h = (HANDLE)p->handle;
    DWORD r = WaitForSingleObject(h, block ? INFINITE : 0);
    if (r == WAIT_TIMEOUT)
        return true;
    if (r != WAIT_OBJECT_0)
        return false;
    DWORD status;
    if (!GetExitCodeProcess(h, &status))
        return false;
    CloseHandle(h);
    p->handle = 0;
    *done = true;
    *code = (int)status;
    return true;
}

#else
typedef int sf_priv_Stream;
#define SF_BUILD_PRIV_NO_STREAM (-1)
static void sf_priv_stream_close(sf_priv_Stream s) {
    if (s >= 0)
        close(s);
}

static int sf_priv_cloexec(int fd) {
    if (fd < 0)
        return -1;
    if (fd < 3) {
        int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        close(fd);
        return copy;
    }
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool sf_priv_pipe(sf_priv_Stream p[2]) {
    int q[2];
    if (pipe(q))
        return false;
    p[0] = sf_priv_cloexec(q[0]);
    p[1] = sf_priv_cloexec(q[1]);
    if (p[0] >= 0 && p[1] >= 0)
        return true;
    sf_priv_stream_close(p[0]);
    sf_priv_stream_close(p[1]);
    return false;
}

static sf_priv_Stream sf_priv_redirect(const char *p, bool input, bool append) {
    return sf_priv_cloexec(
        open(p, O_CLOEXEC | (input ? O_RDONLY : O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC)),
             0666));
}

/* A private environment vector for one child: the caller's environ is only
   read, never mutated. The appended entry is owned by the returned vector. */
static char **sf_priv_environment_override(const char *epoch) {
    size_t count = 0;
    while (environ && environ[count])
        count++;
    char **env = sf_priv_mem(NULL, (count + 2) * sizeof *env);
    if (count)
        memcpy(env, environ, count * sizeof *env);
    static const char prefix[] = "SOURCE_DATE_EPOCH=";
    size_t plen = sizeof prefix - 1, vlen = strlen(epoch);
    char *entry = sf_priv_mem(NULL, plen + vlen + 1);
    memcpy(entry, prefix, plen);
    memcpy(entry + plen, epoch, vlen + 1);
    env[count] = entry;
    env[count + 1] = NULL;
    return env;
}
static void sf_priv_environment_override_free(char **env) {
    if (!env)
        return;
    size_t count = 0;
    while (env[count])
        count++;
    free(env[count - 1]);
    free(env);
}

static bool sf_priv_spawn(char *const *argv, sf_priv_Stream in, sf_priv_Stream out,
                          sf_priv_Stream err, SF_Process *p, const char *epoch) {
    pid_t pid;
    int e;
    char **override = epoch ? sf_priv_environment_override(epoch) : NULL;
    char **envp = override ? override : environ;
    if (in < 0 && out < 0 && err < 0)
        e = posix_spawnp(&pid, argv[0], NULL, NULL, argv, envp);
    else {
        posix_spawn_file_actions_t a;
        e = posix_spawn_file_actions_init(&a);
        if (e) {
            errno = e;
            sf_priv_environment_override_free(override);
            return false;
        }
        int fds[] = {in, out, err};
        for (int i = 0; i < 3 && !e; i++)
            if (fds[i] >= 0)
                e = posix_spawn_file_actions_adddup2(&a, fds[i], i);
        if (!e)
            e = posix_spawnp(&pid, argv[0], &a, NULL, argv, envp);
        posix_spawn_file_actions_destroy(&a);
    }
    sf_priv_environment_override_free(override);
    if (e) {
        errno = e;
        perror(argv[0]);
        return false;
    }
    p->handle = (uintptr_t)pid;
    return true;
}

static bool sf_priv_wait(SF_Process *p, bool block, bool *done, int *code) {
    if (!p || !p->handle || !done || !code)
        return false;
    *done = false;
    int status;
    pid_t pid;
    do
        pid = waitpid((pid_t)p->handle, &status, block ? 0 : WNOHANG);
    while (pid < 0 && errno == EINTR);
    if (pid < 0) {
        if (errno == ECHILD)
            p->handle = 0;
        return false;
    }
    if (!pid)
        return true;
    p->handle = 0;
    *done = true;
    *code = WIFEXITED(status)     ? WEXITSTATUS(status)
            : WIFSIGNALED(status) ? 128 + WTERMSIG(status)
                                  : 1;
    return true;
}

#endif
static bool sf_priv_stream_valid(sf_priv_Stream s) {
    return s != SF_BUILD_PRIV_NO_STREAM;
}

static bool sf_priv_start(const SF_Command *c, sf_priv_Stream in, sf_priv_Stream out,
                          SF_Process *p) {
    if (!c || !c->argv || !c->argv[0] || !p || p->handle || (c->stderr_to_stdout && c->err))
        return false;
    if ((c->in && sf_priv_stream_valid(in)) || (c->out && sf_priv_stream_valid(out)))
        return false;
    /* Open stdout only once when merging stderr. */
    if (c->out && c->err && !strcmp(c->out, c->err))
        return false;
    const char *paths[] = {c->in, c->out, c->err};
    bool append[] = {false, c->append_out, c->append_err};
    sf_priv_Stream streams[] = {in, out, SF_BUILD_PRIV_NO_STREAM};
    sf_priv_Stream owned[] = {SF_BUILD_PRIV_NO_STREAM, SF_BUILD_PRIV_NO_STREAM,
                              SF_BUILD_PRIV_NO_STREAM};
    bool ok = true;
    for (size_t i = 0; ok && i < 3; i++)
        if (paths[i]) {
            owned[i] = streams[i] = sf_priv_redirect(paths[i], i == 0, append[i]);
            ok = sf_priv_stream_valid(owned[i]);
        }
    if (ok && c->stderr_to_stdout && !sf_priv_stream_valid(streams[1])) {
#ifdef _WIN32
        streams[1] = GetStdHandle(STD_OUTPUT_HANDLE);
        if (streams[1] == INVALID_HANDLE_VALUE)
            streams[1] = NULL;
#else
        owned[1] = streams[1] = sf_priv_cloexec(dup(STDOUT_FILENO));
        ok = sf_priv_stream_valid(owned[1]);
#endif
    }
    if (ok) {
        ok = sf_priv_spawn(c->argv, streams[0], streams[1],
                           c->stderr_to_stdout ? streams[1] : streams[2], p, NULL);
    } else
        errno = EINVAL;
    for (size_t i = 0; i < 3; i++)
        sf_priv_stream_close(owned[i]);
    return ok;
}

bool sf_process_start(const SF_Command *c, SF_Process *p) {
    return sf_priv_start(c, SF_BUILD_PRIV_NO_STREAM, SF_BUILD_PRIV_NO_STREAM, p);
}

bool sf_process_wait(SF_Process *p, int *code) {
    bool done;
    return sf_priv_wait(p, true, &done, code) && done;
}

bool sf_process_poll(SF_Process *p, bool *done, int *code) {
    return sf_priv_wait(p, false, done, code);
}

/* Pipe endpoints are closed by the coordinator; started children are reaped. */
/* Process networks are interpreted directly, without a generic executor. */
bool sf_run(const SF_Command *c) {
    SF_Process p = {0};
    int code;
    return sf_process_start(c, &p) && sf_process_wait(&p, &code) &&
           (!code || sf_priv_exit_error(c->argv[0], code));
}
bool sf_pipeline(const SF_Command *cmd, size_t n) {
    if (!cmd || !n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!cmd[i].argv || !cmd[i].argv[0] || (i && cmd[i].in) || (i + 1 < n && cmd[i].out))
            return false;
    SF_Process *ps = sf_priv_zero(n, sizeof *ps);
    sf_priv_Stream in = SF_BUILD_PRIV_NO_STREAM;
    size_t i = 0;
    for (; i < n; i++) {
        sf_priv_Stream ends[2] = {SF_BUILD_PRIV_NO_STREAM, SF_BUILD_PRIV_NO_STREAM};
        if (i + 1 < n && !sf_priv_pipe(ends))
            break;
        bool ok = sf_priv_start(cmd + i, in, ends[1], ps + i);
        sf_priv_stream_close(in);
        sf_priv_stream_close(ends[1]);
        in = ends[0];
        if (!ok)
            break;
    }
    sf_priv_stream_close(in);
    bool ok = i == n;
    for (size_t j = 0; j < i; j++) {
        int code;
        bool done = sf_process_wait(ps + j, &code);
        if (!done || code)
            ok = false;
    }
    free(ps);
    return ok;
}

/* Platform file observations. Windows uses file IDs and ChangeTime, not the
   CRT's creation-time ctime, which would weaken the incremental contract. */
#ifdef _WIN32
typedef struct {
    uint64_t st_dev, st_ino, st_mode, st_size, st_nlink;
    struct timespec st_mtim, st_ctim;
} sf_priv_Stat;
enum { sf_priv_regular = 1, sf_priv_directory_type = 2, sf_priv_symlink = 3 };
static int sf_priv_win_error(void) {
    DWORD e = GetLastError();
    errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT
            : e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS  ? EEXIST
                                                                   : EACCES;
    return -1;
}

static struct timespec sf_priv_win_time(LARGE_INTEGER t) {
    int64_t ticks = t.QuadPart - INT64_C(116444736000000000);
    struct timespec r = {(time_t)(ticks / 10000000), (long)(ticks % 10000000) * 100};
    if (r.tv_nsec < 0) {
        r.tv_sec--;
        r.tv_nsec += 1000000000;
    }
    return r;
}

static int sf_priv_handle_stat(HANDLE h, sf_priv_Stat *s) {
    BY_HANDLE_FILE_INFORMATION i;
    FILE_BASIC_INFO b;
    if (!GetFileInformationByHandle(h, &i) ||
        !GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b))
        return sf_priv_win_error();
    uint64_t mode = (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? sf_priv_symlink
                    : (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)   ? sf_priv_directory_type
                                                                        : sf_priv_regular;
    *s = (sf_priv_Stat){i.dwVolumeSerialNumber,
                        ((uint64_t)i.nFileIndexHigh << 32) | i.nFileIndexLow,
                        mode | ((uint64_t)i.dwFileAttributes << 8),
                        ((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow,
                        i.nNumberOfLinks,
                        sf_priv_win_time(b.LastWriteTime),
                        sf_priv_win_time(b.ChangeTime)};
    return 0;
}

static int sf_priv_stat_impl(const char *p, sf_priv_Stat *s, bool follow) {
    HANDLE h = sf_priv_create_file(
        p, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT));
    if (h == INVALID_HANDLE_VALUE)
        return sf_priv_win_error();
    int r = sf_priv_handle_stat(h, s);
    CloseHandle(h);
    return r;
}

static int sf_priv_lstat(const char *p, sf_priv_Stat *s) {
    return sf_priv_stat_impl(p, s, false);
}

static int sf_priv_stat(const char *p, sf_priv_Stat *s) {
    return sf_priv_stat_impl(p, s, true);
}

static int sf_priv_fstat(int fd, sf_priv_Stat *s) {
    return sf_priv_handle_stat((HANDLE)_get_osfhandle(fd), s);
}

static bool sf_priv_isreg(uint64_t mode) {
    return (mode & 255) == sf_priv_regular;
}

static bool sf_priv_isdir(uint64_t mode) {
    return (mode & 255) == sf_priv_directory_type;
}

static int sf_priv_open_read(const char *p) {
    HANDLE h =
        sf_priv_create_file(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT);
    if (h == INVALID_HANDLE_VALUE)
        return sf_priv_win_error();
    sf_priv_Stat s;
    if (sf_priv_handle_stat(h, &s) || !sf_priv_isreg(s.st_mode)) {
        CloseHandle(h);
        errno = EINVAL;
        return -1;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (fd < 0)
        CloseHandle(h);
    return fd;
}

static int sf_priv_close(int fd) {
    return _close(fd);
}

static int sf_priv_read(int fd, void *p, unsigned n) {
    return _read(fd, p, n);
}

static FILE *sf_priv_fdopen(int fd, const char *m) {
    return _fdopen(fd, m);
}

static int sf_priv_path_call(const char *p, int (*operation)(const wchar_t *)) {
    sf_priv_Wide w;
    if (!sf_priv_wide(&w, p))
        return -1;
    int result = operation(w.value);
    sf_priv_wide_free(&w);
    return result;
}
static int sf_priv_unlink(const char *p) {
    sf_priv_Wide w;
    if (!sf_priv_wide(&w, p))
        return -1;
    DWORD error = ERROR_SUCCESS;
    for (unsigned attempt = 0;; ++attempt) {
        if (DeleteFileW(w.value)) {
            error = ERROR_SUCCESS;
            break;
        }
        error = GetLastError();
        if (attempt == 4 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED))
            break;
        Sleep(25);
    }
    sf_priv_wide_free(&w);
    if (error == ERROR_SUCCESS)
        return 0;
    SetLastError(error);
    return sf_priv_win_error();
}
static int sf_priv_mkdir(const char *p) {
    return sf_priv_path_call(p, _wmkdir);
}

/* MoveFileExW can reject a destination still open with FILE_SHARE_DELETE.
   Windows 10 supports atomic replacement while existing readers keep the old
   file. Use the ABI values because Vista-targeted SDK headers omit these names. */
static bool sf_priv_replace_open(const wchar_t *from, const wchar_t *to) {
    const FILE_INFO_BY_HANDLE_CLASS rename_ex = (FILE_INFO_BY_HANDLE_CLASS)22; /* FileRenameInfoEx */
    const DWORD flags = 1 | 2; /* FILE_RENAME_FLAG_REPLACE_IF_EXISTS | POSIX_SEMANTICS */
    size_t n = wcslen(to);
    if (n > 32767)
        return false;
    HANDLE file = CreateFileW(from, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD bytes = (DWORD)(n * sizeof *to);
    DWORD size = (DWORD)sizeof(FILE_RENAME_INFO) + bytes;
    FILE_RENAME_INFO *info = sf_priv_zero(1, size);
    /* Flags occupies the first DWORD in the extended FILE_RENAME_INFO. */
    memcpy(info, &flags, sizeof flags);
    info->FileNameLength = bytes;
    memcpy(info->FileName, to, bytes + sizeof *to);
    bool ok = SetFileInformationByHandle(file, rename_ex, info, size) != 0;
    free(info);
    CloseHandle(file);
    return ok;
}
static bool sf_priv_win_move(const char *a, const char *b, DWORD flags) {
    sf_priv_Wide x, y;
    bool have_x = sf_priv_wide(&x, a);
    bool have_y = sf_priv_wide(&y, b);
    bool ok = false;
    if (have_x && have_y)
        for (unsigned attempt = 0;; ++attempt) {
            if ((ok = MoveFileExW(x.value, y.value, flags) != 0))
                break;
            DWORD error = GetLastError();
            if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)
                break;
            if (attempt == 4) {
                if (flags & MOVEFILE_REPLACE_EXISTING)
                    ok = sf_priv_replace_open(x.value, y.value);
                break;
            }
            Sleep(25);
        }
    sf_priv_wide_free(&x);
    sf_priv_wide_free(&y);
    return ok;
}
static bool sf_priv_replace(const char *a, const char *b) {
    return sf_priv_win_move(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
/* ReplaceFileW atomically swaps a running image and keeps the previous one
   in backup; unlike two MoveFileExW calls, a crash cannot hide both names. */
#ifdef SF_BUILD_CLI
static bool sf_priv_replace_image(const char *image, const char *replacement, const char *backup) {
    sf_priv_Wide a = {0}, b = {0}, c = {0};
    bool ok = sf_priv_wide(&a, image) && sf_priv_wide(&b, replacement) &&
              sf_priv_wide(&c, backup) &&
              ReplaceFileW(a.value, b.value, c.value, REPLACEFILE_WRITE_THROUGH, NULL, NULL) != 0;
    sf_priv_wide_free(&a);
    sf_priv_wide_free(&b);
    sf_priv_wide_free(&c);
    return ok;
}
#endif

static int sf_priv_temp(char *p) {
    size_t n = strlen(p);
    if (n < 6)
        return -1;
    for (unsigned i = 0; i < 1024; i++) {
        snprintf(p + n - 6, 7, "%06lx",
                 (unsigned long)((GetCurrentProcessId() + GetTickCount() + i) & 0xffffff));
        sf_priv_Wide w;
        if (!sf_priv_wide(&w, p))
            return -1;
        /* A directory occupying the generated name (for example a staged
           tree) makes _wopen fail with something other than EEXIST. Treat any
           existing path as a collision and try the next suffix. */
        DWORD present = GetFileAttributesW(w.value);
        if (present != INVALID_FILE_ATTRIBUTES) {
            sf_priv_wide_free(&w);
            continue;
        }
        int fd = _wopen(w.value, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY | _O_NOINHERIT,
                        _S_IREAD | _S_IWRITE);
        sf_priv_wide_free(&w);
        if (fd >= 0)
            return fd;
        if (errno != EEXIST)
            return -1;
    }
    return -1;
}

static char *sf_priv_cwd(void) {
    wchar_t *w = _wgetcwd(NULL, 0);
    char *s = w ? sf_priv_utf8(w) : NULL;
    free(w);
    return sf_priv_owned_path(s);
}

char *sf_executable_path(const char *argv0) {
    (void)argv0;
    wchar_t *w = sf_priv_mem(NULL, 32768 * sizeof *w);
    DWORD n = GetModuleFileNameW(NULL, w, 32768);
    char *p = n && n < 32768 ? sf_priv_utf8(w) : NULL;
    free(w);
    return p;
}

#else
typedef struct stat sf_priv_Stat;
#define sf_priv_lstat lstat
#define sf_priv_stat stat
#define sf_priv_fstat fstat
#define sf_priv_isreg S_ISREG
#define sf_priv_isdir S_ISDIR
static int sf_priv_open_read(const char *p) {
    return open(p, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
}

#define sf_priv_close close
#define sf_priv_read read
#define sf_priv_fdopen fdopen
#define sf_priv_unlink unlink
static int sf_priv_mkdir(const char *p) {
    return mkdir(p, 0777);
}

static bool sf_priv_replace(const char *a, const char *b) {
    return rename(a, b) == 0;
}

#define sf_priv_temp mkstemp
static char *sf_priv_cwd(void) {
    return sf_priv_owned_path(getcwd(NULL, 0));
}

static char **sf_priv_environment(void) {
    return environ;
}

char *sf_executable_path(const char *argv0) {
#ifdef __linux__
    char *path = realpath("/proc/self/exe", NULL);
    if (!path) {
        /* The kernel publishes the invocation path even without procfs.
           Resolve it as a path, not a new search of the current PATH. */
        const char *execfn = (const char *)(uintptr_t)getauxval(AT_EXECFN);
        if (execfn && *execfn)
            path = realpath(execfn, NULL);
    }
    if (path)
        return sf_priv_owned_path(path);
#elif defined(__APPLE__)
    char stack[1024];
    uint32_t size = sizeof stack;
    if (!_NSGetExecutablePath(stack, &size))
        return sf_priv_owned_path(realpath(stack, NULL));
    if (size > sizeof stack) {
        char *name = sf_priv_mem(NULL, size);
        char *path = !_NSGetExecutablePath(name, &size) ? realpath(name, NULL) : NULL;
        free(name);
        if (path)
            return sf_priv_owned_path(path);
    }
#endif
    return argv0 ? sf_priv_tool(argv0) : NULL;
}

#endif

/* Every binary reader uses the same no-follow open. On Windows this
   requests FILE_SHARE_DELETE so writers may replace a published record. */
static FILE *sf_priv_read_stream(const char *path, sf_priv_Stat *snapshot) {
    int fd = sf_priv_open_read(path);
    if (fd < 0)
        return NULL;
    if (snapshot && (sf_priv_fstat(fd, snapshot) || !sf_priv_isreg(snapshot->st_mode) ||
                     snapshot->st_nlink != 1)) {
        sf_priv_close(fd);
        return NULL;
    }
    FILE *f = sf_priv_fdopen(fd, "rb");
    if (!f)
        sf_priv_close(fd);
    return f;
}

static struct timespec sf_priv_mtime(const sf_priv_Stat *st) {
#ifdef __APPLE__
    return st->st_mtimespec;
#else
    return st->st_mtim;
#endif
}
static struct timespec sf_priv_ctime(const sf_priv_Stat *st) {
#ifdef __APPLE__
    return st->st_ctimespec;
#else
    return st->st_ctim;
#endif
}

/* One no-follow observation, with explicit treatment of a missing parent.
   The general residual accepts ENOTDIR as absence; mutation paths do not. */
static SF_Result sf_priv_probe(const char *path, sf_priv_Stat *st, bool missing_parent) {
    if (!sf_priv_lstat(path, st))
        return SF_REUSED;
    return errno == ENOENT || (missing_parent && errno == ENOTDIR) ? SF_PENDING : SF_ERROR;
}

static bool sf_priv_regular_product(const sf_priv_Stat *st) {
    return sf_priv_isreg(st->st_mode) && st->st_nlink == 1;
}

/* Product admissibility is independent of the evidence policy. */
static SF_Result sf_priv_product_probe(const char *path, sf_priv_Stat *st) {
    SF_Result found = sf_priv_probe(path, st, false);
    return found == SF_REUSED && !sf_priv_regular_product(st) ? SF_ERROR : found;
}

/* Path constructors return owned strings. Traversal rejects unsupported
   objects and propagates callback and enumeration failures. */
static bool sfz_under(const char *p, const char *root) {
    size_t n = strlen(root);
#ifdef _WIN32
    return !_strnicmp(p, root, n) && (!p[n] || p[n] == '/');
#else
    return !strncmp(p, root, n) && (!p[n] || p[n] == '/');
#endif
}
#ifdef _WIN32
/* Win32 strips trailing dots and spaces and maps these device names before
   opening a file. Treat them as noncanonical instead of accepting an alias. */
static bool sfz_win_device_name(const char *p, size_t n) {
    size_t base = 0;
    while (base < n && p[base] != '.')
        base++;
    while (base && (p[base - 1] == ' ' || p[base - 1] == '.'))
        base--;
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL", "CLOCK$"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (strlen(names[i]) == base && !_strnicmp(p, names[i], base))
            return true;
    return base == 4 && (!_strnicmp(p, "COM", 3) || !_strnicmp(p, "LPT", 3)) &&
           p[3] >= '1' && p[3] <= '9';
}
#endif
static bool sfz_relative(const char *p) {
    if (!p || !*p || *p == '/')
        return false;
#ifdef _WIN32
    if (strpbrk(p, "\\:"))
        return false;
#endif
    while (*p) {
        size_t n = strcspn(p, "/");
        if (!n || (n == 1 && *p == '.') || (n == 2 && !strncmp(p, "..", 2)))
            return false;
#ifdef _WIN32
        if (p[n - 1] == '.' || p[n - 1] == ' ' || sfz_win_device_name(p, n))
            return false;
#endif
        p += n;
        if (*p && !*++p)
            return false;
    }
    return true;
}
static bool sfz_depname(const char *p) {
    if (!p || !*p || strpbrk(p, "\t\r\n"))
        return false;
#ifdef _WIN32
    if (((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':' &&
        p[2] == '/')
        p += 2;
    return !strpbrk(p, "\\:");
#else
    /* On POSIX both backslash and colon are legal filename bytes. */
    return true;
#endif
}
const char *sf_path_name(const char *p) {
    if (!p)
        return NULL;
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}
static char *sfz_join_path(SF_Arena *arena, const char *a, const char *b) {
    if (!a || !b)
        return NULL;
    if (!*a || !*b)
        return sfz_concat(arena, a, b, false);
    while (*b == '/')
        b++;
    return sfz_concat(arena, a, b, a[strlen(a) - 1] != '/');
}
char *sf_path_join(const char *a, const char *b) {
    return sfz_join_path(NULL, a, b);
}
char *sf_arena_join(SF_Arena *arena, const char *a, const char *b) {
    return sfz_join_path(arena, a, b);
}
const char *sf_path_extension(const char *path) {
    const char *name = sf_path_name(path);
    if (!name)
        return NULL;
    const char *dot = strrchr(name, '.');
    return dot && dot != name && strcmp(name, "..") ? dot : name + strlen(name);
}
char *sf_arena_stem(SF_Arena *a, const char *path) {
    const char *name = sf_path_name(path);
    return name ? sfz_slice_in(a, name, (size_t)(sf_path_extension(name) - name)) : NULL;
}
char *sf_arena_replace_ext(SF_Arena *a, const char *path, const char *ext) {
    const char *name = sf_path_name(path);
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, "..") || !ext ||
        (*ext && *ext != '.') || strpbrk(ext, "/\\"))
        return NULL;
    size_t n = (size_t)(sf_path_extension(path) - path), m = strlen(ext);
    if (m >= SIZE_MAX - n)
        sf_priv_oom();
    char *out = sfz_alloc(a, n + m + 1, 1);
    memcpy(out, path, n);
    memcpy(out + n, ext, m + 1);
    return out;
}
static char *sfz_parent_path(SF_Arena *arena, const char *p) {
    if (!p || !*p)
        return NULL;
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        n--;
#ifdef _WIN32
    if (n == 2 && p[1] == ':')
        return sfz_concat(arena, p, "/", false);
#endif
    while (n && p[n - 1] != '/')
        n--;
    if (!n)
        return sfz_slice_in(arena, ".", 1);
    while (n > 1 && p[n - 1] == '/') {
#ifdef _WIN32
        if (n == 3 && p[1] == ':')
            break;
#endif
        n--;
    }
    return sfz_slice_in(arena, p, n);
}
char *sf_path_parent(const char *p) {
    return sfz_parent_path(NULL, p);
}
char *sf_arena_parent(SF_Arena *arena, const char *p) {
    return sfz_parent_path(arena, p);
}
void sf_paths_free(SF_Paths *p) {
    if (p) {
        for (size_t i = 0; i < p->n; i++)
            free(p->v[i]);
        free(p->v);
        *p = (SF_Paths){0};
    }
}
static int sfz_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
/* Check every prefix before touching an object. Missing prefixes are fine for
   a non-mutating preflight; existing symlinks never count as directories. */
static SF_Result sfz_dirs_mode(const char *path, bool create, const char *group_root) {
#ifdef _WIN32
    (void)group_root;
#endif
    if (!path || !*path)
        return SF_ERROR;
    char *p = sfz_dup(path);
    size_t n = strlen(p), i = 0;
    SF_Result r = SF_REUSED;
#ifdef _WIN32
    if (strchr(p, '\\')) {
        free(p);
        return SF_ERROR;
    }
    if (p[0] == '/' && p[1] == '/') {
        const char *server = p + 2, *separator = strchr(server, '/');
        if (!separator || !sfz_relative(server) || strchr(server, '?')) {
            free(p);
            return SF_ERROR;
        }
        /* A share is an existing namespace, never a directory we create.
           Validate each prefix beneath it with the regular no-follow probes. */
        const char *share_end = strchr(separator + 1, '/');
        i = share_end ? (size_t)(share_end - p) : n;
    } else if (n >= 2 && p[1] == ':')
        i = 2;
#endif
    while (i < n && p[i] == '/')
        i++;
    for (; i < n;) {
        while (i < n && p[i] != '/')
            i++;
        char c = p[i];
        p[i] = 0;
        sf_priv_Stat st;
        SF_Result k = sf_priv_probe(p, &st, false);
        if (k == SF_REUSED && !sf_priv_isdir(st.st_mode))
            r = SF_ERROR;
        else if (k == SF_ERROR)
            r = SF_ERROR;
        else if (k == SF_PENDING) {
            if (!create) {
                r = SF_PENDING;
                break;
            }
            bool created = sf_priv_mkdir(p) == 0;
            if ((!created && errno != EEXIST) || sf_priv_lstat(p, &st) ||
                !sf_priv_isdir(st.st_mode))
                r = SF_ERROR;
#ifndef _WIN32
            /* Never modify pre-existing directories or ancestors of the cache. */
            else if (created && group_root && sfz_under(p, group_root) && chmod(p, 02770))
                r = SF_ERROR;
#endif
            else
                r = SF_EXECUTED;
        }
        p[i] = c;
        if (r == SF_ERROR)
            break;
        while (i < n && p[i] == '/')
            i++;
    }
    free(p);
    return r;
}
static SF_Result sfz_dirs(const char *path, bool create) {
    return sfz_dirs_mode(path, create, NULL);
}
static SF_Result sfz_parent(const char *p, bool create) {
    char *q = sf_path_parent(p);
    SF_Result r = sfz_dirs(q, create);
    free(q);
    return r;
}
bool sf_mkdirs(const char *p) {
    return sfz_dirs(p, true) != SF_ERROR;
}
static bool sfz_remove(const char *p) {
    return !sf_priv_unlink(p) || errno == ENOENT;
}
static SF_Result sfz_product(const char *p, sf_priv_Stat *st) {
    SF_Result parent = sfz_parent(p, false);
    if (parent != SF_REUSED)
        return parent;
    return sf_priv_product_probe(p, st);
}
/* Native directory source. The walk is the only recursive structural operation. */
typedef struct {
    SF_Paths a;
    const char *suffix;
    bool recursive;
} sfz_Scan;
static bool sfz_scan(void *, const char *, const sf_priv_Stat *, size_t, bool *);
static bool sfz_list(const char *p, SF_Paths *a, sfz_Scan *scan) {
#ifdef _WIN32
    char *pattern = sf_path_join(p, "*");
    sf_priv_Wide w;
    if (!sf_priv_wide(&w, pattern)) {
        free(pattern);
        return false;
    }
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(w.value, &data);
    DWORD error = GetLastError();
    sf_priv_wide_free(&w);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND;
    do {
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L".."))
            continue;
        char name[4 * MAX_PATH];
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data.cFileName, -1, name,
                                 sizeof name, NULL, NULL)) {
            FindClose(h);
            return false;
        }
        /* Discovery only needs the filename. Directories and reparse points
           still go through the no-follow walker. Full tree observations never
           take this shortcut and still collect identity and change times. */
        if (scan && (!scan->suffix || !strchr(scan->suffix, '/')) &&
            !(data.dwFileAttributes &
              (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
            size_t n = strlen(name), m = scan->suffix ? strlen(scan->suffix) : 0;
            if (n >= m && (!m || !strcmp(name + n - m, scan->suffix)))
                SFZ_PUSH(&scan->a, sf_path_join(p, name));
        } else
            SFZ_PUSH(a, sfz_dup(name));
    } while (FindNextFileW(h, &data));
    bool ok = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(h);
#else
    (void)scan;
    DIR *d = opendir(p);
    if (!d)
        return false;
    struct dirent *e;
    bool ok;
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (!e) {
            ok = !errno;
            break;
        }
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            SFZ_PUSH(a, sfz_dup(e->d_name));
    }
    if (closedir(d))
        ok = false;
#endif
    if (a->n > 1)
        qsort(a->v, a->n, sizeof *a->v, sfz_cmp);
    return ok;
}
typedef bool (*sfz_Visit)(void *, const char *, const sf_priv_Stat *, size_t, bool *);
typedef bool (*sfz_Leave)(void *, const char *);
static bool sfz_walk(const char *p, size_t depth, void *ctx, sfz_Visit visit, sfz_Leave leave) {
    sf_priv_Stat st;
    if (sf_priv_lstat(p, &st))
        return false;
    bool dir = sf_priv_isdir(st.st_mode), descend = dir;
    if (!dir && !sf_priv_isreg(st.st_mode))
        return false;
    if (!visit(ctx, p, &st, depth, &descend))
        return false;
    if (!dir || !descend)
        return true;
    SF_Paths a = {0};
    bool ok = sfz_list(p, &a, visit == sfz_scan ? (sfz_Scan *)ctx : NULL);
    size_t i = 0;
    for (; ok && i < a.n; i++) {
        char *q = sf_path_join(p, a.v[i]);
        ok = sfz_walk(q, depth + 1, ctx, visit, leave);
        free(q);
    }
    sf_paths_free(&a);
    return ok && (!leave || leave(ctx, p));
}

/* Successful acquisition returns an owned descriptor; closing releases it. */
#ifdef _WIN32
static int sf_priv_lock(const char *p, bool shared, bool group) {
    (void)shared;
    (void)group;
    HANDLE h =
        sf_priv_create_file(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    sf_priv_Stat s;
    OVERLAPPED o = {0};
    if (sf_priv_handle_stat(h, &s) || !sf_priv_isreg(s.st_mode) ||
        !LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &o)) {
        CloseHandle(h);
        return -1;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY | _O_NOINHERIT);
    if (fd < 0)
        CloseHandle(h);
    return fd;
}

#else
static int sf_priv_lock(const char *p, bool shared, bool group) {
    int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW;
    int fd = open(p, flags | O_CREAT | (group ? O_EXCL : 0), group ? 0660 : 0600);
    if (group && fd >= 0 && fchmod(fd, 0660)) {
        close(fd);
        return -1;
    }
    if (group && fd < 0 && errno == EEXIST)
        fd = open(p, flags);
    if (fd < 0)
        return -1;
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) ||     \
    defined(__OpenBSD__)
    if (shared) {
        /* Independent sessions in one process can share the same cache. */
        int acquired;
        do {
            acquired = flock(fd, LOCK_EX);
        } while (acquired < 0 && errno == EINTR);
        if (acquired < 0) {
            close(fd);
            return -1;
        }
        return fd;
    }
#else
    (void)shared;
#endif
    struct flock l = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    int k;
    do
        k = fcntl(fd, F_SETLKW, &l);
    while (k < 0 && errno == EINTR);
    if (k < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

#endif

/* Encodes physical observations, not task reuse decisions. The digest is
   accepted only after descriptor and pathname observations agree. */
typedef unsigned char sfz_Digest[32];
static void sfz_num(sf_priv_Hash *h, uint64_t v) {
    unsigned char b[8];
    for (unsigned i = 0; i < 8; i++)
        b[i] = (unsigned char)(v >> (8 * i));
    sf_priv_hash_add(h, b, 8);
}
static void sfz_text(sf_priv_Hash *h, const char *s) {
    sfz_num(h, strlen(s));
    sf_priv_hash_add(h, s, strlen(s));
}
static void sfz_stat_hash(sf_priv_Hash *h, const sf_priv_Stat *s) {
    struct timespec modified = sf_priv_mtime(s), changed = sf_priv_ctime(s);
    uint64_t v[] = {s->st_dev,       s->st_ino,        s->st_mode,     s->st_size,     s->st_nlink,
                    modified.tv_sec, modified.tv_nsec, changed.tv_sec, changed.tv_nsec};
    for (size_t i = 0; i < sizeof v / sizeof *v; i++)
        sfz_num(h, v[i]);
}
static bool sfz_same(const void *a, const void *b) {
    return !memcmp(a, b, 32);
}
static void sfz_stamp(const sf_priv_Stat *s, SF_Result k, sfz_Digest d) {
    sf_priv_Hash h = sf_priv_hash_init();
    sfz_num(&h, k);
    if (k == SF_REUSED)
        sfz_stat_hash(&h, s);
    sf_priv_hash_end(&h, d);
}
/* Byte transfer combines emission and hashing without an intermediate buffer. */
static bool sfz_bytes(const char *p, const sf_priv_Stat *expected, FILE *out, sfz_Digest digest) {
    int fd = sf_priv_open_read(p);
    if (fd < 0)
        return false;
    sf_priv_Stat st;
    sfz_Digest before, after;
    sfz_stamp(expected, SF_REUSED, before);
    bool ok = !sf_priv_fstat(fd, &st) && sf_priv_isreg(st.st_mode);
    if (ok) {
        sfz_stamp(&st, SF_REUSED, after);
        ok = sfz_same(before, after);
    }
    sf_priv_Hash h = sf_priv_hash_init();
    unsigned char buf[32768];
    while (ok) {
        long n = sf_priv_read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            ok = false;
            break;
        }
        if (!n)
            break;
        if (digest)
            sf_priv_hash_add(&h, buf, (size_t)n);
        if (out && fwrite(buf, 1, (size_t)n, out) != (size_t)n)
            ok = false;
    }
    if (ok) {
        ok = !sf_priv_fstat(fd, &st);
        if (ok) {
            sfz_stamp(&st, SF_REUSED, after);
            ok = sfz_same(before, after);
        }
    }
    if (sf_priv_close(fd))
        ok = false;
    if (ok) {
        ok = !sf_priv_lstat(p, &st);
        if (ok) {
            sfz_stamp(&st, SF_REUSED, after);
            ok = sfz_same(before, after);
        }
    }
    if (ok && digest)
        sf_priv_hash_end(&h, digest);
    return ok;
}

/* Staging owns temporary names and streams; publish consumes both.
   Wire readers consume their stream and validate bounded bodies; writers
   retain caller-owned streams and report failures before publication. */
static FILE *sfz_stage(const char *p, char **tmp) {
    /* Only the parent comes from the destination. Prefix separation also
       keeps simultaneous unlinked reservations distinct on the Win32 CRT. */
    char *parent = sf_path_parent(p);
    if (!parent)
        return NULL;
    char leaf[40] = ".sf-tmp.XXXXXX";
#ifdef _WIN32
    sf_priv_Hash hash = sf_priv_hash_init();
    sfz_Digest d;
    sf_priv_hash_add(&hash, p, strlen(p));
    sf_priv_hash_end(&hash, d);
    static const char hex[] = "0123456789abcdef";
    for (size_t j = 0; j < 8; j++) {
        leaf[8 + j * 2] = hex[d[j] >> 4];
        leaf[9 + j * 2] = hex[d[j] & 15];
    }
    memcpy(leaf + 24, ".XXXXXX", 8);
#endif
    *tmp = !strcmp(parent, ".") ? sfz_dup(leaf) : sf_path_join(parent, leaf);
    free(parent);
    int fd = sf_priv_temp(*tmp);
    if (fd < 0) {
        free(*tmp);
        *tmp = NULL;
        return NULL;
    }
    FILE *f = sf_priv_fdopen(fd, "wb");
    if (!f) {
        sf_priv_close(fd);
        sfz_remove(*tmp);
        free(*tmp);
        *tmp = NULL;
    }
    return f;
}
static bool sfz_publish(FILE *f, char *tmp, const char *p, bool ok) {
    if (fclose(f))
        ok = false;
    if (ok) {
        ok = sf_priv_replace(tmp, p);
    }
    if (!ok)
        sfz_remove(tmp);
    free(tmp);
    return ok;
}

/* Returned paths are owned; environment values are borrowed. Native lookup
   failures return NULL; environment and directory mutations report failure. */
static char *sfz_public(char *p) {
#ifdef _WIN32
    if (p)
        for (char *s = p; *s; s++)
            if (*s == '\\')
                *s = '/';
#endif
    return p;
}
char *sf_cwd(void) {
    return sfz_public(sf_priv_cwd());
}
bool sf_chdir(const char *p) {
    if (!p)
        return false;
#ifdef _WIN32
    return !sf_priv_path_call(p, _wchdir);
#else
    return !chdir(p);
#endif
}
bool sf_env_set(const char *n, const char *v) {
    if (!n || !*n || strchr(n, '='))
        return false;
#ifdef _WIN32
    sf_priv_Wide name, value;
    bool have_name = sf_priv_wide(&name, n);
    bool have_value = sf_priv_wide(&value, v ? v : "");
    /* The empty value removes the variable, matching unsetenv on POSIX. */
    bool ok = have_name && have_value && !_wputenv_s(name.value, value.value);
    sf_priv_wide_free(&name);
    sf_priv_wide_free(&value);
    return ok;
#else
    /* NULL and "" both unset; this is the portable contract. */
    return v && *v ? !setenv(n, v, 1) : !unsetenv(n);
#endif
}
static char *sf_priv_tool(const char *p) {
    if (!p || !*p)
        return NULL;
#ifdef _WIN32
    sf_priv_Wide tool;
    if (!sf_priv_wide(&tool, p))
        return NULL;
    wchar_t *w = sf_priv_mem(NULL, 32768 * sizeof *w);
    DWORD n = SearchPathW(NULL, tool.value, L".exe", 32768, w, NULL);
    char *q = n && n < 32768 ? sf_priv_utf8(w) : NULL;
    sf_priv_wide_free(&tool);
    free(w);
    sf_priv_Stat st;
    if (q && !sf_priv_stat(q, &st) && sf_priv_isreg(st.st_mode))
        return q;
    free(q);
    return NULL;
#else
    if (strchr(p, '/')) {
        sf_priv_Stat st;
        return !access(p, X_OK) && !sf_priv_stat(p, &st) && sf_priv_isreg(st.st_mode)
                   ? sf_priv_owned_path(realpath(p, NULL))
                   : NULL;
    }
    const char *s = getenv("PATH");
    if (!s)
        s = "/bin:/usr/bin";
    for (;;) {
        size_t n = strcspn(s, ":");
        char *dir = n ? sfz_slice(s, n) : sfz_dup(".");
        char *q = sf_path_join(dir, p), *r = sf_priv_tool(q);
        free(dir);
        free(q);
        if (r || !s[n])
            return r;
        s += n + 1;
    }
#endif
}
char *sf_find_tool(const char *p) {
    return sfz_public(sf_priv_tool(p));
}
char *sf_find_cc(void) {
    const char *cc = getenv("CC");
    if (cc && *cc) {
        char *resolved = sf_find_tool(cc);
        if (!resolved)
            return NULL;
        free(resolved);
        return sfz_dup(cc);
    }
    const char *names[] = {
#ifndef _WIN32
        "cc",
#endif
        "gcc", "clang"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        char *p = sf_find_tool(names[i]);
        if (p) {
            free(p);
            return sfz_dup(names[i]);
        }
    }
    return NULL;
}

SF_Result sf_copy_file(const char *a, const char *b) {
    if (!a || !sfz_relative(b) || sfz_parent(a, false) != SF_REUSED)
        return SF_ERROR;
    sf_priv_Stat x, y;
    sfz_Digest dx, dy, copy;
    if (sf_priv_lstat(a, &x) || !sf_priv_isreg(x.st_mode))
        return SF_ERROR;
    SF_Result k = sfz_product(b, &y);
    if (k == SF_ERROR)
        return k;
    if (k == SF_REUSED) {
        if (x.st_dev == y.st_dev && x.st_ino == y.st_ino)
            return SF_ERROR;
        if (!sfz_bytes(a, &x, NULL, dx) || !sfz_bytes(b, &y, NULL, dy))
            return SF_ERROR;
#ifdef _WIN32
        if (sfz_same(dx, dy))
            return SF_REUSED;
#else
        if (sfz_same(dx, dy) && (x.st_mode & 0777) == (y.st_mode & 0777))
            return SF_REUSED;
#endif
    }
    if (sfz_parent(b, true) == SF_ERROR)
        return SF_ERROR;
    char *tmp;
    FILE *f = sfz_stage(b, &tmp);
    if (!f)
        return SF_ERROR;
    bool ok =
        sfz_bytes(a, &x, f, k == SF_REUSED ? copy : NULL) && (k != SF_REUSED || sfz_same(dx, copy));
#ifndef _WIN32
    if (ok)
        ok = !fchmod(fileno(f), x.st_mode & 0777);
#endif
    return sfz_publish(f, tmp, b, ok) ? SF_EXECUTED : SF_ERROR;
}
typedef struct {
    const char *src, *dst;
    bool changed;
} sfz_Copy;
static bool sfz_copy_visit(void *v, const char *p, const sf_priv_Stat *st, size_t depth,
                           bool *dir) {
    (void)st;
    sfz_Copy *c = v;
    if (!depth && !*dir)
        return false;
    char *q = sf_path_join(c->dst, p + strlen(c->src));
    SF_Result k = *dir ? sfz_dirs(q, true) : sf_copy_file(p, q);
    free(q);
    c->changed |= k == SF_EXECUTED;
    return k != SF_ERROR;
}
SF_Result sf_copy_tree(const char *a, const char *b) {
    if (!sfz_relative(a) || !sfz_relative(b) || sfz_under(a, b) || sfz_under(b, a) ||
        sfz_parent(a, false) != SF_REUSED)
        return SF_ERROR;
    sfz_Copy c = {a, b, false};
    return sfz_walk(a, 0, &c, sfz_copy_visit, NULL) ? (c.changed ? SF_EXECUTED : SF_REUSED)
                                                    : SF_ERROR;
}
static bool sfz_delete_visit(void *ctx, const char *p, const sf_priv_Stat *st, size_t depth,
                             bool *dir) {
    (void)ctx;
    (void)st;
    (void)depth;
    return *dir || sfz_remove(p);
}
static bool sfz_delete_dir(void *ctx, const char *p) {
    (void)ctx;
#ifdef _WIN32
    return !sf_priv_path_call(p, _wrmdir);
#else
    return !rmdir(p);
#endif
}
bool sf_remove_tree(const char *p) {
    if (!sfz_relative(p))
        return false;
    SF_Result k = sfz_parent(p, false);
    if (k != SF_REUSED)
        return k == SF_PENDING;
    sf_priv_Stat st;
    k = sf_priv_probe(p, &st, false);
    return k == SF_PENDING ||
           (k == SF_REUSED && sfz_walk(p, 0, NULL, sfz_delete_visit, sfz_delete_dir));
}
static bool sfz_scan(void *v, const char *p, const sf_priv_Stat *st, size_t depth, bool *descend) {
    sfz_Scan *s = v;
    if (!depth && !*descend)
        return false;
    if (*descend) {
        *descend = !depth || s->recursive;
        return true;
    }
    size_t n = strlen(p), m = s->suffix ? strlen(s->suffix) : 0;
    if (sf_priv_isreg(st->st_mode) && n >= m && (!m || !strcmp(p + n - m, s->suffix)))
        SFZ_PUSH(&s->a, sfz_dup(p));
    return true;
}
bool sf_sources(const char *p, const char *suffix, bool recursive, SF_Paths *out) {
    if (!out || out->v || out->n || !p || sfz_parent(p, false) != SF_REUSED)
        return false;
    sfz_Scan s = {.suffix = suffix, .recursive = recursive};
    bool ok = sfz_walk(p, 0, &s, sfz_scan, NULL);
    if (ok) {
        if (s.a.n > 1)
            qsort(s.a.v, s.a.n, sizeof *s.a.v, sfz_cmp);
        *out = s.a;
    } else
        sf_paths_free(&s.a);
    return ok;
}
