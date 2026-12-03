#include "tests/sched_demo.h"

#include "lib/kprintf.h"
#include "clock/clock.h"
#include "proc/proc.h"

static void kworker(void)
{
    uint64_t before = clock_ticks();
    KASSERT(sched_sleep(3) == 0 && clock_ticks() - before >= 3);
    kprintf("[verify] timer queue %s slept at least 3 ticks\n", current->name);
    for (int i = 0; i < 12; i++) {
        kprintf("[sched] pid=%d tick=%d\n", current->pid, i);
        for (volatile int spin = 0; spin < 20000000; spin++) {
        }
        sched_check();
    }
#ifdef MONO_VERIFY
    if (current->dispatches == 0) {
        panic("[verify] worker was not dispatched");
    }
    kprintf("[verify] scheduler %s dispatches=%d max_wait_ticks=%d\n",
            current->name, (int)current->dispatches, (int)current->max_ready_wait);
#endif
    kprintf("[sched] pid=%d done\n", current->pid);
    thread_exit();
}

void sched_demo_start(void)
{
    thread_create("worker-a", kworker);
    thread_create("worker-b", kworker);
    kprintf("[sched] demo ready: two kernel threads, slice=5 ticks\n");
    proc_dump();
}
