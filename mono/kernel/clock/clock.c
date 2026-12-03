#include "clock/clock.h"

#include "arch.h"
#include "console.h"
#include "irq/irq.h"
#include "lib/kprintf.h"
#include "proc/proc.h"
#include "syscall/syscall.h"
#include "trace/trace.h"

static uint64_t ticks;

static void timer_irq(void *context)
{
    (void)context;
#ifdef MONO_TRACE
    trace_sample(TRACE_TIMER_LAG, arch_timer_lag());
#endif
    arch_timer_ack();
    ticks++;
    sched_tick();
    console_input_poll();
    if (ticks <= 3) {
        console_write("[clock] tick ");
        console_write_dec(ticks);
        console_write("\n");
    }
}

void clock_init(void)
{
    ticks = 0;
    KASSERT(irq_register(arch_timer_irq(), timer_irq, 0) == 0);
    arch_timer_start();
    kprintf("[clock] 10 ms scheduler timer armed\n");
}

uint64_t clock_ticks(void)
{
    uint64_t flags = arch_intr_save();
    uint64_t value = ticks;
    arch_intr_restore(flags);
    return value;
}
