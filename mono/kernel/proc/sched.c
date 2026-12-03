#include "proc/proc.h"

#include "arch.h"
#include "clock/clock.h"
#include "lib/kprintf.h"
#include "mm/vm.h"
#include "trace/trace.h"

#define TIME_SLICE_TICKS 5u
#ifndef MONO_SCHED_POLICY
#define MONO_SCHED_POLICY 0
#endif

/* Values are matched by SCHED in the Makefile. */
enum { SCHED_RR, SCHED_FCFS, SCHED_SJF, SCHED_SRTF, SCHED_PRIORITY, SCHED_MLFQ, SCHED_EDF };

struct sched_ops {
    void (*enqueue)(struct proc *);
    void (*dequeue)(struct proc *);
    struct proc *(*pick_next)(void);
    int (*tick)(struct proc *);
};

static struct proc *head, *tail, *sleepers;
static int need_resched;
static unsigned boost_epoch;

void swtch(struct context *old, struct context *new);

static void enqueue(struct proc *p)
{
    KASSERT(!p->on_runq);
    p->run_prev = tail;
    p->run_next = 0;
    if (tail) {
        tail->run_next = p;
    } else {
        head = p;
    }
    tail = p;
    p->on_runq = 1;
}

static void dequeue(struct proc *p)
{
    if (!p->on_runq) {
        return;
    }
    if (p->run_prev) {
        p->run_prev->run_next = p->run_next;
    } else {
        head = p->run_next;
    }
    if (p->run_next) {
        p->run_next->run_prev = p->run_prev;
    } else {
        tail = p->run_prev;
    }
    p->run_prev = p->run_next = 0;
    p->on_runq = 0;
}

static unsigned effective_level(const struct proc *p)
{
    return p->boost_epoch == boost_epoch ? p->mlfq_level : 0;
}

static uint64_t policy_key(const struct proc *p)
{
    switch (MONO_SCHED_POLICY) {
    case SCHED_SJF: return p->burst_hint;
    case SCHED_SRTF: return p->burst_remaining;
    case SCHED_PRIORITY: return p->priority_hint;
    case SCHED_MLFQ: return effective_level(p);
    case SCHED_EDF: return p->deadline_hint;
    default: return 0;
    }
}

static struct proc *pick_next(void)
{
    struct proc *best = head;
    if (MONO_SCHED_POLICY != SCHED_RR && MONO_SCHED_POLICY != SCHED_FCFS) {
        for (struct proc *p = head; p; p = p->run_next) {
            if (policy_key(p) < policy_key(best)) {
                best = p; /* Equal keys retain FIFO order. */
            }
        }
    }
    return best;
}

static int policy_tick(struct proc *p)
{
    p->runtime_ticks++;
    if (p->burst_remaining) {
        p->burst_remaining--;
    }
    if (MONO_SCHED_POLICY == SCHED_FCFS || MONO_SCHED_POLICY == SCHED_SJF) {
        return 0; /* cooperative until yield, wait or exit */
    }
    if (MONO_SCHED_POLICY == SCHED_MLFQ && p->boost_epoch != boost_epoch) {
        p->boost_epoch = boost_epoch;
        p->mlfq_level = 0;
        p->slice_left = 2;
    }
    if (p->slice_left > 0) {
        p->slice_left--;
    }
    if (p->slice_left == 0) {
        if (head && MONO_SCHED_POLICY == SCHED_MLFQ && p->mlfq_level < 2) {
            p->mlfq_level++;
        }
        return 1;
    }
    if (MONO_SCHED_POLICY == SCHED_SRTF || MONO_SCHED_POLICY == SCHED_EDF ||
        MONO_SCHED_POLICY == SCHED_PRIORITY || MONO_SCHED_POLICY == SCHED_MLFQ) {
        struct proc *other = pick_next();
        return other && policy_key(other) < policy_key(p);
    }
    return 0;
}

static const struct sched_ops policy = {enqueue, dequeue, pick_next, policy_tick};

void sched_init(void)
{
    head = tail = sleepers = 0;
    need_resched = 0;
    boost_epoch = 0;
}

void sched_make_ready(struct proc *p)
{
    uint64_t flags = arch_intr_save();
    if (p->state != PROC_READY || !p->on_runq) {
        p->ready_since = clock_ticks();
    }
    p->state = PROC_READY;
    if (p != proc_idle() && !p->on_runq) {
        policy.enqueue(p);
        if (current == proc_idle()) {
            need_resched = 1;
        }
    }
    arch_intr_restore(flags);
}

void sched_forget(struct proc *p)
{
    policy.dequeue(p);
    KASSERT(!p->on_sleepq);
}

void sched_set_hints(struct proc *p, unsigned priority, unsigned estimate,
                     uint64_t deadline)
{
    uint64_t flags = arch_intr_save();
    p->priority_hint = priority;
    p->burst_hint = estimate ? estimate : 1;
    p->burst_remaining = p->burst_hint;
    p->deadline_hint = deadline;
    arch_intr_restore(flags);
}

static void record_dispatch(struct proc *p)
{
    uint64_t wait = clock_ticks() - p->ready_since;
    if (wait > p->max_ready_wait) {
        p->max_ready_wait = wait;
    }
    p->dispatches++;
    if (p->boost_epoch != boost_epoch) {
        p->boost_epoch = boost_epoch;
        p->mlfq_level = 0;
    }
    p->slice_left = MONO_SCHED_POLICY == SCHED_MLFQ ? 2u << p->mlfq_level : TIME_SLICE_TICKS;
}

void sched(void)
{
    uint64_t started = trace_now();
    struct proc *prev = current;
    KASSERT(!prev->preempt_depth);
    proc_reap_detached();
    if (prev->state == PROC_RUNNING && prev != proc_idle()) {
        if (!head) {
            prev->slice_left = TIME_SLICE_TICKS;
            return;
        }
        sched_make_ready(prev);
    }

    struct proc *next = policy.pick_next();
    if (!next) {
        next = proc_idle();
        KASSERT(next && (next->state == PROC_READY || next == prev));
    } else {
        policy.dequeue(next);
    }

    if (prev != next && prev == proc_idle()) {
        prev->state = PROC_READY;
    }
    record_dispatch(next);
    next->state = PROC_RUNNING;
    need_resched = 0;
    if (prev != next) {
        current = next;
        vm_switch(next->pagetable);
        trace_end(TRACE_SCHED, started, 1);
        swtch(&prev->ctx, &next->ctx);
    }
}

void yield(void)
{
    uint64_t flags = arch_intr_save();
    if (current->state == PROC_RUNNING) {
        sched_make_ready(current);
    }
    sched();
    arch_intr_restore(flags);
}

static int time_before(uint64_t a, uint64_t b)
{
    return (int64_t)(a - b) < 0;
}

int sched_sleep(uint64_t duration)
{
    if (duration > (uint64_t)INT32_MAX) {
        return -1;
    }
    if (!duration) {
        yield();
        return 0;
    }
    uint64_t flags = arch_intr_save();
    struct proc *p = current;
    p->sleep_until = clock_ticks() + duration;
    struct proc **link = &sleepers;
    while (*link && !time_before(p->sleep_until, (*link)->sleep_until)) {
        link = &(*link)->sleep_next;
    }
    p->sleep_next = *link;
    *link = p;
    p->on_sleepq = 1;
    p->state = PROC_SLEEPING;
    sched();
    arch_intr_restore(flags);
    return 0;
}

void sched_tick(void)
{
    uint64_t now = clock_ticks();
    while (sleepers && !time_before(now, sleepers->sleep_until)) {
        struct proc *p = sleepers;
        sleepers = p->sleep_next;
        p->sleep_next = 0;
        p->on_sleepq = 0;
        sched_make_ready(p);
    }
    if (MONO_SCHED_POLICY == SCHED_MLFQ && (now % 64u) == 0) {
        boost_epoch++;
    }
    if (current && current->state == PROC_RUNNING) {
        if (current == proc_idle()) {
            need_resched |= head != 0;
        } else {
            need_resched |= policy.tick(current);
        }
    }
}

int sched_need_resched(void)
{
    return need_resched;
}

int sched_can_preempt(void)
{
    return head && current && need_resched && !current->preempt_depth &&
           current->state == PROC_RUNNING;
}

void sched_clear_need_resched(void)
{
    need_resched = 0;
}

void sched_check(void)
{
    uint64_t flags = arch_intr_save();
    if (need_resched != 0 && current && !current->preempt_depth) {
        need_resched = 0;
        yield();
    }
    arch_intr_restore(flags);
}

#ifdef MONO_VERIFY
void sched_policy_selftest(void)
{
    struct proc *a = proc_alloc();
    struct proc *b = proc_alloc();
    KASSERT(a && b && head == 0);
    sched_set_hints(a, 3, 15, 100);
    sched_set_hints(b, 2, 3, 50);
    a->mlfq_level = 2;
    sched_make_ready(a);
    sched_make_ready(a); /* duplicate wake must not insert a second link */
    sched_make_ready(b);
    struct proc *expect = MONO_SCHED_POLICY == SCHED_RR ||
                          MONO_SCHED_POLICY == SCHED_FCFS ? a : b;
    KASSERT(policy.pick_next() == expect);
    proc_free(expect);
    KASSERT(policy.pick_next() == (expect == a ? b : a));
    proc_free(expect == a ? b : a);
    KASSERT(!head && !tail);
    kprintf("[verify] scheduler policy ordering and duplicate wake ok id=%d\n",
            MONO_SCHED_POLICY);
}
#endif
