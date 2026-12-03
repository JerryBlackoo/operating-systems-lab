#include "arch.h"
#include "arch/riscv/csr.h"
#include "arch/riscv/sbi.h"

#define TICKS_10MS 100000UL

unsigned arch_timer_irq(void) { return 5; }

void arch_timer_start(void)
{
    sbi_set_timer(csr_read(time) + TICKS_10MS);
}

void arch_timer_ack(void)
{
    arch_timer_start();
}


uint64_t arch_measure_ticks(void) { return csr_read(time); }
uint64_t arch_measure_hz(void) { return TICKS_10MS * 100ULL; }
