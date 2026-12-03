#include "sync/sem.h"

#include "arch.h"
#include "lib/kprintf.h"

#include <limits.h>

/* The waiter lives on its blocked kernel stack; post unlinks it before wakeup. */
struct sem_waiter {
    struct proc *proc;
    struct sem_waiter *next;
    volatile int granted;
};

void sem_init(struct sem *s, int count)
{
    if (count < 0) {
        panic("[sync] negative semaphore count");
    }
    s->count = count;
    s->head = 0;
    s->tail = 0;
}

void sem_wait(struct sem *s)
{
    uint64_t flags = arch_intr_save();

    if (s->count > 0) {
        s->count--;
    } else {
        struct sem_waiter waiter;
        waiter.proc = current;
        waiter.next = 0;
        waiter.granted = 0;
        if (s->tail != 0) {
            s->tail->next = &waiter;
        } else {
            s->head = &waiter;
        }
        s->tail = &waiter;
        do {
            current->state = PROC_SLEEPING;
            sched();
        } while (!waiter.granted);
    }
    arch_intr_restore(flags);
}

void sem_post(struct sem *s)
{
    uint64_t flags = arch_intr_save();
    struct sem_waiter *w = s->head;

    if (w != 0) {
        s->head = w->next;
        if (s->head == 0) {
            s->tail = 0;
        }
        /* Hand off directly: a newly arriving thread cannot steal this permit. */
        w->granted = 1;
        if (w->proc->state == PROC_SLEEPING) {
            sched_make_ready(w->proc);
        }
    } else {
        if (s->count == INT_MAX) {
            panic("[sync] semaphore count overflow");
        }
        s->count++;
    }
    arch_intr_restore(flags);
}
