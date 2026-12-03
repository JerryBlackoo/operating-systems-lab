#include "ipc/pipe.h"

#include "lib/kprintf.h"
#include "memory/heap.h"
#include "shared/abi/syscall.h"
#include "sync/wait.h"

#define PIPE_CAP 512u

struct pipe {
    struct mutex lock;
    struct condvar readable, writable;
    unsigned head, used;
    int reader, writer;
    uint8_t ring[PIPE_CAP];
};

struct pipe *pipe_create(void)
{
    struct pipe *p = kcalloc(1, sizeof(*p));
    if (p) {
        mutex_init(&p->lock);
        cond_init(&p->readable);
        cond_init(&p->writable);
        p->reader = p->writer = 1;
    }
    return p;
}

int pipe_read(struct pipe *p, void *dst, uint32_t len)
{
    if (!len) return 0;
    uint8_t *out = dst;
    mutex_lock(&p->lock);
    while (!p->used && p->writer) {
        cond_wait(&p->readable, &p->lock);
    }
    if (len > p->used) len = p->used;
    for (uint32_t i = 0; i < len; ++i) {
        out[i] = p->ring[p->head];
        p->head = (p->head + 1) % PIPE_CAP;
    }
    p->used -= len;
    cond_broadcast(&p->writable);
    mutex_unlock(&p->lock);
    return (int)len;
}

int pipe_write(struct pipe *p, const void *src, uint32_t len)
{
    if (!len) return 0;
    const uint8_t *in = src;
    mutex_lock(&p->lock);
    uint32_t done = 0;
    while (done < len) {
        while (p->used == PIPE_CAP && p->reader) {
            cond_wait(&p->writable, &p->lock);
        }
        if (!p->reader) {
            mutex_unlock(&p->lock);
            return done ? (int)done : OS_EPIPE;
        }
        while (p->used < PIPE_CAP && done < len) {
            p->ring[(p->head + p->used++) % PIPE_CAP] = in[done++];
        }
        cond_broadcast(&p->readable);
    }
    mutex_unlock(&p->lock);
    return (int)done;
}

void pipe_close(struct pipe *p, int write_end)
{
    mutex_lock(&p->lock);
    if (write_end) {
        KASSERT(p->writer);
        p->writer = 0;
        cond_broadcast(&p->readable);
    } else {
        KASSERT(p->reader);
        p->reader = 0;
        cond_broadcast(&p->writable);
    }
    int last = !p->reader && !p->writer;
    mutex_unlock(&p->lock);
    if (last) {
        KASSERT(kfree(p) == 0);
    }
}
