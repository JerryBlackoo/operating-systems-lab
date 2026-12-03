#include "arch.h"

#define TIMER_BASE 0xF8F00600UL
#define TIMER_LOAD 0x00
#define TIMER_CONTROL 0x08
#define TIMER_ISR 0x0c
#define TICKS_10MS 3333333u

unsigned arch_timer_irq(void) { return 29; }

void arch_timer_start(void)
{
    mmio_write32(TIMER_BASE + TIMER_CONTROL, 0);
    mmio_write32(TIMER_BASE + TIMER_ISR, 1);
    mmio_write32(TIMER_BASE + TIMER_LOAD, TICKS_10MS);
    mmio_write32(TIMER_BASE + TIMER_CONTROL, 7);
}

void arch_timer_ack(void)
{
    mmio_write32(TIMER_BASE + TIMER_ISR, 1);
}
