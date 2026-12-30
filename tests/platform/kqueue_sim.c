/* Exercise the actual waiting loop on Linux with an interrupted kevent
   and both generations of NetBSD's udata type. No kernel emulation. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
typedef struct {
    uintptr_t handle;
} fake_process;
typedef struct {
    fake_process p;
} sfz_Job;
static int calls;
struct kevent {
    uintptr_t ident;
    unsigned flags;
#ifdef OLD_UDATA
    intptr_t udata;
#else
    void *udata;
#endif
};
#define EV_ERROR 0x4000
#define EV_SET(e, id, f, opts, notes, data, u) (*(e) = (struct kevent){id, 0, u})
static int kqueue(void) {
    return 9;
}
static int kevent(int fd, struct kevent *in, int n, struct kevent *out, int capacity,
                  void *timeout) {
    assert(fd == 9 && in == out && n == 2 && capacity == 2 && !timeout);
    assert(in[0].ident == 101 && in[1].ident == 102);
    if (!calls++) {
        out[0].ident = 0;
        errno = EINTR;
        return -1;
    }
    out[0] = in[1];
    return 1;
}
static void close(int fd) {
    assert(fd == 9);
}
static void sfz_pause(unsigned ms) {
    assert(ms == 1);
}
static bool sf_process_poll(fake_process *p, bool *done, int *code) {
    (void)code;
    assert(p->handle == 101 || p->handle == 102);
    *done = false;
    return true;
}
static bool sf_process_wait(fake_process *p, int *code) {
    *code = 0;
    return p->handle == 102;
}
#define sf_priv_zero calloc
#undef __linux__
#define __NetBSD__ 1
#include "../../src/process_wait.inc"
int main(void) {
    sfz_Job jobs[] = {{{101}}, {{102}}};
    size_t index = 0;
    int status = -1;
    assert(sfz_wait_any(jobs, 2, &index, &status));
    assert(calls == 2 && index == 1 && status == 0);
    puts("kqueue simulation: EINTR, poll, fresh changelist and exact PID OK");
    return 0;
}
