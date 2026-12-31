/* Include the released header once with test-only I/O interposition. The
   separate worker binary always uses the real OS calls. */
#define _XOPEN_SOURCE 700
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum Point { BYTES, LOAD, WRITE, FLUSH, MOVE, SPAWN, WAIT, FINISH, ACCEPT, ALLOC, POINT_COUNT };
static const char *const names[] = {"bytes", "read", "write",  "flush",  "move",
                                    "spawn", "wait", "finish", "accept", "alloc"};
static size_t calls[POINT_COUNT], nth;
static enum Point selected = POINT_COUNT;
static bool injected;
static bool hit(enum Point p) {
    calls[p]++;
    if (p != selected || calls[p] != nth)
        return false;
    injected = true;
    errno = p == WRITE || p == FLUSH ? ENOSPC : p == ALLOC ? ENOMEM : EIO;
    return true;
}

/* Crash points deliberately terminate without returning through the engine,
   so no cleanup handler or rollback path can run. They are separate from the
   recoverable fault counters above and are selected only by the test driver. */
enum CrashPoint { CRASH_WRITE, CRASH_WROTE, CRASH_CLOSE, CRASH_CLOSED, CRASH_MOVE, CRASH_MOVED,
                  CRASH_ROLLBACK_MOVE, CRASH_ROLLBACK_MOVED, CRASH_SPAWNED, CRASH_WAIT,
                  CRASH_REMOVE, CRASH_REMOVED, CRASH_POINT_COUNT };
static const char *const crash_names[] = {"write", "wrote", "close", "closed", "move", "moved",
                                          "rollback-move", "rollback-moved", "spawned", "wait",
                                          "remove", "removed"};
static size_t crash_calls[CRASH_POINT_COUNT], crash_nth;
static enum CrashPoint crash_selected = CRASH_POINT_COUNT;
static void abrupt(void) {
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 99);
    ExitProcess(99);
#else
    _exit(99);
#endif
}
static void crash_point(enum CrashPoint p) {
    crash_calls[p]++;
    if (p == crash_selected && crash_calls[p] == crash_nth)
        abrupt();
}
static void crash_move_point(bool after) {
    crash_point(after ? CRASH_MOVED : CRASH_MOVE);
    crash_point(after ? CRASH_ROLLBACK_MOVED : CRASH_ROLLBACK_MOVE);
}

/* A short transfer can already have modified the temporary file. Also model
   a delayed write error on close, after relinquishing the descriptor. */
static FILE *writer;
static size_t read_block(void *buf, size_t size, size_t n, FILE *f) {
    return fread(buf, size, hit(LOAD) ? n / 2 : n, f);
}
static size_t write_block(const void *buf, size_t size, size_t n, FILE *f) {
    writer = f;
    crash_point(CRASH_WRITE);
    size_t result = fwrite(buf, size, hit(WRITE) ? n / 2 : n, f);
    crash_point(CRASH_WROTE);
    return result;
}
static int close_stream(FILE *f) {
    bool dirty = writer == f;
    if (dirty)
        writer = NULL;
    if (dirty)
        crash_point(CRASH_CLOSE);
    int result = fclose(f);
    if (dirty && hit(FLUSH))
        result = EOF;
    if (dirty)
        crash_point(CRASH_CLOSED);
    return result;
}
#undef fread
#undef fwrite
#define fread read_block
#define fwrite write_block
#define fclose close_stream
#define calloc(n, s) (hit(ALLOC) ? NULL : calloc((n), (s)))
#define realloc(p, n) (hit(ALLOC) ? NULL : realloc((p), (n)))
#ifdef _WIN32
#define _read(...) (hit(BYTES) ? -1 : _read(__VA_ARGS__))
static BOOL crash_move(LPCWSTR from, LPCWSTR to, DWORD flags) {
    crash_move_point(false);
    if (hit(MOVE)) {
        SetLastError(ERROR_DISK_FULL);
        return FALSE;
    }
    BOOL result = MoveFileExW(from, to, flags);
    if (result)
        crash_move_point(true);
    return result;
}
#define MoveFileExW(...) crash_move(__VA_ARGS__)
#ifdef SF_BUILD_CLI
static BOOL crash_replace_file(LPCWSTR image, LPCWSTR replacement, LPCWSTR backup, DWORD flags,
                               LPVOID context, LPVOID reserved) {
    crash_point(CRASH_MOVE);
    BOOL result = ReplaceFileW(image, replacement, backup, flags, context, reserved);
    if (result)
        crash_point(CRASH_MOVED);
    return result;
}
#define ReplaceFileW(...) crash_replace_file(__VA_ARGS__)
#endif
static BOOL crash_create_process(LPCWSTR application, LPWSTR command,
                                 LPSECURITY_ATTRIBUTES process_attributes,
                                 LPSECURITY_ATTRIBUTES thread_attributes, BOOL inherit,
                                 DWORD flags, LPVOID environment, LPCWSTR directory,
                                 LPSTARTUPINFOW startup, LPPROCESS_INFORMATION information) {
    if (hit(SPAWN)) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    BOOL result = CreateProcessW(application, command, process_attributes, thread_attributes,
                                 inherit, flags, environment, directory, startup, information);
    if (result)
        crash_point(CRASH_SPAWNED);
    return result;
}
#define CreateProcessW(...) crash_create_process(__VA_ARGS__)
static DWORD crash_wait_object(HANDLE handle, DWORD milliseconds) {
    crash_point(CRASH_WAIT);
    return WaitForSingleObject(handle, milliseconds);
}
#define WaitForSingleObject(...) crash_wait_object(__VA_ARGS__)
#define GetExitCodeProcess(...)                                                                    \
    (hit(WAIT) ? (SetLastError(ERROR_INVALID_HANDLE), FALSE) : GetExitCodeProcess(__VA_ARGS__))
static BOOL crash_delete_file(LPCWSTR path) {
    crash_point(CRASH_REMOVE);
    BOOL result = DeleteFileW(path);
    if (result)
        crash_point(CRASH_REMOVED);
    return result;
}
#define DeleteFileW(...) crash_delete_file(__VA_ARGS__)
#else
/* Lose one status only after reaping the child. No orphan on test failure. */
static pid_t wait_status(pid_t pid, int *status, int flags) {
    crash_point(CRASH_WAIT);
    pid_t result = waitpid(pid, status, flags);
    if (result > 0 && hit(WAIT)) {
        errno = ECHILD;
        return -1;
    }
    return result;
}
static int crash_rename(const char *from, const char *to) {
    crash_move_point(false);
    if (hit(MOVE))
        return -1;
    int result = rename(from, to);
    if (!result)
        crash_move_point(true);
    return result;
}
#define rename(a, b) crash_rename((a), (b))
#define read(...) (hit(BYTES) ? -1 : read(__VA_ARGS__))
static int crash_spawnp(pid_t *pid, const char *file, const posix_spawn_file_actions_t *actions,
                        const posix_spawnattr_t *attributes, char *const argv[],
                        char *const envp[]) {
    if (hit(SPAWN))
        return EAGAIN;
    int result = posix_spawnp(pid, file, actions, attributes, argv, envp);
    if (!result)
        crash_point(CRASH_SPAWNED);
    return result;
}
#define posix_spawnp(...) crash_spawnp(__VA_ARGS__)
#define waitpid wait_status
static int crash_unlink(const char *path) {
    crash_point(CRASH_REMOVE);
    int result = unlink(path);
    if (!result)
        crash_point(CRASH_REMOVED);
    return result;
}
#define unlink(path) crash_unlink(path)
#endif
#define SF_BUILD_IMPLEMENTATION
#include "sf_build_v3.h"
#undef fread
#undef fwrite
#undef fclose
#undef calloc
#undef realloc
#ifdef _WIN32
#undef _read
#undef MoveFileExW
#undef ReplaceFileW
#undef CreateProcessW
#undef WaitForSingleObject
#undef GetExitCodeProcess
#undef DeleteFileW
#else
#undef rename
#undef read
#undef posix_spawnp
#undef waitpid
#undef unlink
#endif
