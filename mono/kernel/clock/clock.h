#ifndef KERNEL_CLOCK_CLOCK_H
#define KERNEL_CLOCK_CLOCK_H

#include <stdint.h>

/* 编程第一次时钟比较值；调用后时钟中断源可用，但全局中断尚未打开。 */
void clock_init(void);

uint64_t clock_ticks(void);

#endif
