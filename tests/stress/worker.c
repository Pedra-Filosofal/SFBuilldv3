/* Deterministic recipe commands. The gate is outside the observed source
   tree and only controls when an already staged result may be returned. */
#define _XOPEN_SOURCE 700
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}
static void save(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    assert(f && fputs(data, f) >= 0 && !fclose(f));
}
static void append(char *buf, const char *path) {
    size_t n = strlen(buf);
    assert(n < 4095);
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t bytes = fread(buf + n, 1, 4095 - n, f);
    assert(feof(f) && !ferror(f) && !fclose(f));
    buf[n + bytes] = '\0';
}
static void pause_tick(void) {
#ifdef _WIN32
    Sleep(10);
#else
    nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
#endif
}
static int wait_release(void) {
    for (int i = 0; !exists("release"); i++) {
        if (i == 3000)
            return 90;
        pause_tick();
    }
    return 0;
}
#ifndef _WIN32
static int make_dir(const char *path) {
    return mkdir(path, 0755);
}
static int file_mode(const char *path, mode_t mode) {
    return chmod(path, mode);
}
#else
static int make_dir(const char *path) {
    return _mkdir(path);
}
static int file_mode(const char *path, int mode) {
    (void)path;
    (void)mode;
    return 0;
}
#endif
#ifdef _WIN32
/* _spawnv splits an unquoted argv[0] containing spaces. Quote the executable
   explicitly and wait for the grandchild so the gate covers the whole tree. */
static int run_leaf(const char *exe) {
    wchar_t image[4096], command[4110];
    int n = MultiByteToWideChar(CP_UTF8, 0, exe, -1, image, 4096);
    if (n <= 0)
        return 91;
    if (_snwprintf(command, 4110, L"\"%ls\" leaf", image) < 0)
        return 91;
    STARTUPINFOW si = {0};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessW(image, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return 91;
    DWORD wait = WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code;
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &code))
        code = 92;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}
#endif
int main(int argc, char **argv) {
    assert(argc >= 2);
    const char *tag = argv[1];
    char data[4096] = {0};
    if (!strcmp(tag, "leaf")) {
        if (exists("gate")) {
            save("ready-leaf", "waiting");
            int status = wait_release();
            if (status)
                return status;
        }
        save("finished-leaf", "done");
        return 0;
    }
    if (!strcmp(tag, "tree") || !strcmp(tag, "prog") || !strcmp(tag, "hidden")) {
        if (!strcmp(tag, "hidden"))
            append(data, "hidden");
        else {
            assert(argc >= 4);
            strcpy(data, tag);
            append(data, argv[3]);
        }
        if (!strcmp(tag, "tree")) {
            char path[4096];
            if (make_dir(argv[2]) || file_mode(argv[2], 0755))
                return 93;
            snprintf(path, sizeof path, "%s/a", argv[2]);
            save(path, data);
            if (file_mode(path, 0644))
                return 93;
            snprintf(path, sizeof path, "%s/sub", argv[2]);
            if (make_dir(path) || file_mode(path, 0755))
                return 93;
            snprintf(path, sizeof path, "%s/sub/b", argv[2]);
            save(path, data);
            if (file_mode(path, 0644))
                return 93;
        } else {
            save(argv[2], data);
            if (!strcmp(tag, "prog") && file_mode(argv[2], 0755))
                return 93;
        }
        return 0;
    }
    if (!strcmp(tag, "L") || !strcmp(tag, "Lchild")) {
        assert(argc >= 3);
        if (exists("gate")) {
            save(!strcmp(tag, "Lchild") ? "ready-Lchild" : "ready-L", "waiting");
            if (!strcmp(tag, "Lchild")) {
#ifdef _WIN32
                int leaf = run_leaf(argv[0]);
                if (leaf)
                    return leaf;
#else
                char *args[] = {argv[0], "leaf", NULL};
                pid_t child = fork();
                if (child < 0)
                    return 91;
                if (!child) {
                    char *args[] = {argv[0], "leaf", NULL};
                    execv(argv[0], args);
                    _exit(127);
                }
                int status;
                while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
                }
#endif
            } else {
                int status = wait_release();
                if (status)
                    return status;
            }
        }
        save(argv[2], "late");
        save(!strcmp(tag, "Lchild") ? "finished-Lchild" : "finished-L", "done");
        return 0;
    }
    if (!strcmp(tag, "pair")) {
        assert(argc >= 5);
        char selector[4096] = {0};
        append(selector, "src/selector");
        const char *header = !strcmp(selector, "a") ? "src/a" : "src/b";
        append(data, header);
        save(argv[3], data);
        append(data, "src/left");
        save(argv[2], data);
        save(argv[4], !strcmp(selector, "a") ? "sf: src/a\n" : "sf: src/b\n");
    } else {
        assert(argc >= 3);
        strcpy(data, tag);
        for (int i = 3; i < argc; i++)
            append(data, argv[i]);
        save(argv[2], data);
    }
    if (exists("gate")) {
        char ready[64];
        snprintf(ready, sizeof ready, "ready-%s", tag);
        save(ready, "staged");
        int status = wait_release();
        if (status)
            return status;
    }
    return exists("fail-worker") ? 23 : 0;
}
