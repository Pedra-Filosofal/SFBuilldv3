/* Deterministic recipe commands. The gate is outside the observed source
   tree and only controls when an already staged result may be returned. */
#define _XOPEN_SOURCE 700
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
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
int main(int argc, char **argv) {
    assert(argc >= 4);
    const char *tag = argv[1];
    char data[4096] = {0};
    if (!strcmp(tag, "pair")) {
        char selector[4096] = {0};
        append(selector, "src/selector");
        const char *header = !strcmp(selector, "a") ? "src/a" : "src/b";
        append(data, header);
        save(argv[3], data);
        append(data, "src/left");
        save(argv[2], data);
        save(argv[4], !strcmp(selector, "a") ? "sf: src/a\n" : "sf: src/b\n");
    } else {
        strcpy(data, tag);
        for (int i = 3; i < argc; i++)
            append(data, argv[i]);
        save(argv[2], data);
    }
    if (exists("gate")) {
        char ready[64];
        snprintf(ready, sizeof ready, "ready-%s", tag);
        save(ready, "staged");
        for (int i = 0; !exists("release"); i++) {
            if (i == 3000)
                return 90;
#ifdef _WIN32
            Sleep(10);
#else
            nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
#endif
        }
    }
    return exists("fail-worker") ? 23 : 0;
}
