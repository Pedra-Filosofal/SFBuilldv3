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

/* A short transfer can already have modified the temporary file. Also model
   a delayed write error on close, after relinquishing the descriptor. */
static FILE *writer;
static size_t read_block(void *buf, size_t size, size_t n, FILE *f) {
    return fread(buf, size, hit(LOAD) ? n / 2 : n, f);
}
static size_t write_block(const void *buf, size_t size, size_t n, FILE *f) {
    writer = f;
    return fwrite(buf, size, hit(WRITE) ? n / 2 : n, f);
}
static int close_stream(FILE *f) {
    bool dirty = writer == f;
    if (dirty)
        writer = NULL;
    int result = fclose(f);
    return dirty && hit(FLUSH) ? EOF : result;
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
#define MoveFileExW(...)                                                                           \
    (hit(MOVE) ? (SetLastError(ERROR_DISK_FULL), FALSE) : MoveFileExW(__VA_ARGS__))
#define CreateProcessW(...)                                                                        \
    (hit(SPAWN) ? (SetLastError(ERROR_NOT_ENOUGH_MEMORY), FALSE) : CreateProcessW(__VA_ARGS__))
#define GetExitCodeProcess(...)                                                                    \
    (hit(WAIT) ? (SetLastError(ERROR_INVALID_HANDLE), FALSE) : GetExitCodeProcess(__VA_ARGS__))
#else
/* Lose one status only after reaping the child. No orphan on test failure. */
static pid_t wait_status(pid_t pid, int *status, int flags) {
    pid_t result = waitpid(pid, status, flags);
    if (result > 0 && hit(WAIT)) {
        errno = ECHILD;
        return -1;
    }
    return result;
}
#define rename(a, b) (hit(MOVE) ? -1 : rename((a), (b)))
#define read(...) (hit(BYTES) ? -1 : read(__VA_ARGS__))
#define posix_spawnp(...) (hit(SPAWN) ? EAGAIN : posix_spawnp(__VA_ARGS__))
#define waitpid wait_status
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
#undef CreateProcessW
#undef GetExitCodeProcess
#else
#undef rename
#undef read
#undef posix_spawnp
#undef waitpid
#endif
