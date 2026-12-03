#include "arch.h"

#define TIMER_BASE 0xF8F00600UL
#define TIMER_LOAD 0x00
#define TIMER_COUNTER 0x04
#define TIMER_CONTROL 0x08
#define TIMER_ISR 0x0c
#define TICKS_10MS 3333333u
#define GLOBAL_TIMER 0xF8F00200UL
static int counter_ready;

unsigned arch_timer_irq(void) { return 29; }

void arch_timer_start(void)
{
    mmio_write32(TIMER_BASE + TIMER_CONTROL, 0);
    mmio_write32(TIMER_BASE + TIMER_ISR, 1);
    mmio_write32(TIMER_BASE + TIMER_LOAD, TICKS_10MS);
    mmio_write32(TIMER_BASE + TIMER_CONTROL, 7);
#ifdef MONO_TRACE
    mmio_write32(GLOBAL_TIMER + 8, 1);
    counter_ready = 1;
#endif
}

void arch_timer_ack(void)
{
    mmio_write32(TIMER_BASE + TIMER_ISR, 1);
}


uint64_t arch_measure_ticks(void)
{
    if (!counter_ready) return 0;
    uint32_t high, low;
    do {
        high = mmio_read32(GLOBAL_TIMER + 4);
        low = mmio_read32(GLOBAL_TIMER);
    } while (mmio_read32(GLOBAL_TIMER + 4) != high);
    return ((uint64_t)high << 32) | low;
}

uint64_t arch_measure_hz(void) { return TICKS_10MS * 100ULL; }


uint64_t arch_timer_lag(void)
{
    uint32_t counter = mmio_read32(TIMER_BASE + TIMER_COUNTER);
    return counter <= TICKS_10MS ? TICKS_10MS - counter : 0;
}
