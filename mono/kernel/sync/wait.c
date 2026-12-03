#include "sync/wait.h"

#include "arch.h"
#include "lib/kprintf.h"

struct wait_node {
    struct proc *proc;
    struct wait_node *next;
    volatile int woken;
};

uint64_t spin_lock_irqsave(struct spinlock *lock)
{
    uint64_t flags = arch_intr_save();
    KASSERT(current && !lock->owner);
    lock->owner = current;
    current->preempt_depth++;
    return flags;
}

void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags)
{
    KASSERT(current && lock->owner == current && current->preempt_depth);
    current->preempt_depth--;
    lock->owner = 0;
    arch_intr_restore(flags);
}

void waitq_init(struct wait_queue *q)
{
    q->head = q->tail = 0;
}

void waitq_wait(struct wait_queue *q, struct mutex *m)
{
    uint64_t flags = arch_intr_save();
    KASSERT(current && m->owner == current && !current->preempt_depth);
    struct wait_node node = {current, 0, 0};
    if (q->tail) {
        q->tail->next = &node;
    } else {
        q->head = &node;
    }
    q->tail = &node;
    mutex_unlock(m);
    do {
        current->state = PROC_SLEEPING;
        sched();
    } while (!node.woken);
    mutex_lock(m);
    arch_intr_restore(flags);
}

static void wake_one(struct wait_queue *q)
{
    struct wait_node *node = q->head;
    if (!node) {
        return;
    }
    q->head = node->next;
    if (!q->head) {
        q->tail = 0;
    }
    KASSERT(!node->woken && node->proc->state == PROC_SLEEPING);
    node->woken = 1;
    sched_make_ready(node->proc);
}

void waitq_wake_one(struct wait_queue *q)
{
    uint64_t flags = arch_intr_save();
    wake_one(q);
    arch_intr_restore(flags);
}

void waitq_wake_all(struct wait_queue *q)
{
    uint64_t flags = arch_intr_save();
    while (q->head) {
        wake_one(q);
    }
    arch_intr_restore(flags);
}

void cond_init(struct condvar *cv) { waitq_init(&cv->queue); }
void cond_wait(struct condvar *cv, struct mutex *m) { waitq_wait(&cv->queue, m); }
void cond_signal(struct condvar *cv) { waitq_wake_one(&cv->queue); }
void cond_broadcast(struct condvar *cv) { waitq_wake_all(&cv->queue); }

void completion_init(struct completion *c)
{
    mutex_init(&c->lock);
    cond_init(&c->changed);
    c->done = 0;
}

void completion_wait(struct completion *c)
{
    mutex_lock(&c->lock);
    while (!c->done) {
        cond_wait(&c->changed, &c->lock);
    }
    mutex_unlock(&c->lock);
}

void completion_finish(struct completion *c)
{
    mutex_lock(&c->lock);
    c->done = 1;
    cond_broadcast(&c->changed);
    mutex_unlock(&c->lock);
}

void rwlock_init(struct rwlock *rw)
{
    mutex_init(&rw->lock);
    cond_init(&rw->changed);
    rw->writer = 0;
    rw->readers = rw->pending_writers = 0;
}

void rwlock_read_lock(struct rwlock *rw)
{
    mutex_lock(&rw->lock);
    while (rw->writer || rw->pending_writers) {
        cond_wait(&rw->changed, &rw->lock);
    }
    rw->readers++;
    mutex_unlock(&rw->lock);
}

void rwlock_read_unlock(struct rwlock *rw)
{
    mutex_lock(&rw->lock);
    KASSERT(rw->readers && !rw->writer);
    if (--rw->readers == 0) {
        cond_broadcast(&rw->changed);
    }
    mutex_unlock(&rw->lock);
}

void rwlock_write_lock(struct rwlock *rw)
{
    mutex_lock(&rw->lock);
    KASSERT(rw->writer != current);
    rw->pending_writers++;
    while (rw->writer || rw->readers) {
        cond_wait(&rw->changed, &rw->lock);
    }
    rw->pending_writers--;
    rw->writer = current;
    mutex_unlock(&rw->lock);
}

void rwlock_write_unlock(struct rwlock *rw)
{
    mutex_lock(&rw->lock);
    KASSERT(rw->writer == current);
    rw->writer = 0;
    cond_broadcast(&rw->changed);
    mutex_unlock(&rw->lock);
}
