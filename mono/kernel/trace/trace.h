#ifndef MONO_TRACE_H
#define MONO_TRACE_H

#include <stdint.h>

enum trace_kind { TRACE_SYSCALL, TRACE_SCHED, TRACE_IRQ, TRACE_TIMER_LAG, TRACE_PMM, TRACE_MAP,
                  TRACE_TLB, TRACE_FORK, TRACE_FAULT, TRACE_SWAPIN, TRACE_SWAPOUT,
                  TRACE_IO_READ, TRACE_IO_WRITE, TRACE_IO_FLUSH, TRACE_NKINDS };

#ifdef MONO_TRACE
uint64_t trace_now(void);
void trace_end(enum trace_kind kind, uint64_t start, uint64_t value);
void trace_sample(enum trace_kind kind, uint64_t sample);
void trace_report(int dump);
#ifdef MONO_VERIFY
void trace_block_bench(void);
#endif
#else
static inline uint64_t trace_now(void) { return 0; }
static inline void trace_end(enum trace_kind kind, uint64_t start, uint64_t value)
{ (void)kind; (void)start; (void)value; }
#endif

#endif
