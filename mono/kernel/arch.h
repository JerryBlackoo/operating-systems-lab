#ifndef KERNEL_ARCH_H
#define KERNEL_ARCH_H

#include <stdint.h>

/* 当前架构/平台的简短名称，用于启动日志。 */
const char *arch_name(void);

/* 控制台使用的硬件描述，用于启动日志。 */
const char *arch_console_info(void);

/* 安装异常向量与中断控制器；此时全局中断仍然关闭。 */
void arch_init(void);

/* 打开 CPU 全局中断。 */
void arch_irq_enable(void);

/* 空闲等待一次中断。 */
void arch_idle(void);

/* 关闭/恢复 CPU 全局中断；save 返回恢复所需的状态。 */
uint64_t arch_intr_save(void);
void arch_intr_restore(uint64_t flags);
void arch_intr_disable(void);

/* IRQ controller / clock device and ordered MMIO. */
int arch_irq_route(unsigned line);
unsigned arch_timer_irq(void);
void arch_timer_start(void);
void arch_timer_ack(void);
uint64_t arch_measure_ticks(void);
uint64_t arch_measure_hz(void);
uint64_t arch_timer_lag(void);
void arch_mmio_barrier(void);
void arch_sync_executable(uint64_t pa, uint64_t len);
#ifdef PLATFORM_ZYNQ
void arch_dma_prepare(uintptr_t pa, uint32_t len, int device_writes);
void arch_dma_finish(uintptr_t pa, uint32_t len);
#endif

static inline uint8_t mmio_read8(uintptr_t addr)
{
    uint8_t v = *(volatile uint8_t *)addr;
    arch_mmio_barrier();
    return v;
}

static inline uint32_t mmio_read32(uintptr_t addr)
{
    uint32_t v = *(volatile uint32_t *)addr;
    arch_mmio_barrier();
    return v;
}

static inline void mmio_write8(uintptr_t addr, uint8_t val)
{
    arch_mmio_barrier();
    *(volatile uint8_t *)addr = val;
    arch_mmio_barrier();
}

static inline void mmio_write32(uintptr_t addr, uint32_t val)
{
    arch_mmio_barrier();
    *(volatile uint32_t *)addr = val;
    arch_mmio_barrier();
}

/* 停机；不返回。 */
__attribute__((noreturn)) void arch_halt(void);

#endif
