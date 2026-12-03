#ifndef KERNEL_SYNC_WAIT_H
#define KERNEL_SYNC_WAIT_H

#include "sync/mutex.h"

struct spinlock { struct proc *owner; };
uint64_t spin_lock_irqsave(struct spinlock *lock);
void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags);

struct wait_node;
struct wait_queue { struct wait_node *head, *tail; };
void waitq_init(struct wait_queue *q);
/* Atomically release m to sleep, then reacquire m on wake. Use a predicate loop. */
void waitq_wait(struct wait_queue *q, struct mutex *m);
void waitq_wake_one(struct wait_queue *q);
void waitq_wake_all(struct wait_queue *q);

struct condvar { struct wait_queue queue; };
void cond_init(struct condvar *cv);
void cond_wait(struct condvar *cv, struct mutex *m);
void cond_signal(struct condvar *cv);
void cond_broadcast(struct condvar *cv);

struct completion { struct mutex lock; struct condvar changed; int done; };
void completion_init(struct completion *c);
void completion_wait(struct completion *c);
void completion_finish(struct completion *c);

struct rwlock {
    struct mutex lock;
    struct condvar changed;
    unsigned readers, pending_writers;
    struct proc *writer;
};
void rwlock_init(struct rwlock *rw);
void rwlock_read_lock(struct rwlock *rw);
void rwlock_read_unlock(struct rwlock *rw);
void rwlock_write_lock(struct rwlock *rw);
void rwlock_write_unlock(struct rwlock *rw);

#endif
