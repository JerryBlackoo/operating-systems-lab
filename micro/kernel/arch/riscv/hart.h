/*
 * hart.h — per-hart 私有状态。
 *
 * 为什么需要它：
 *   trap 入口是汇编，它必须在不查内存表的前提下知道「我的内核栈在哪」。
 *   查表不行——那时 satp 可能已经指向别的地址空间，查表本身就可能踩空。
 *
 * 协议（本模块的第一不变量）：
 *   S-mode 全程 tp == &hart_local[hartid]，内核代码不修改它。
 *   当且仅当 hart 在 U-mode 执行时，sscratch 持有该线程的内核栈顶。
 *   S-mode 执行期间 sscratch 恒为 0；trap.S 靠这个零值区分陷入来源。
 *
 * U-mode 的 tp 属于用户上下文：trap.S 把它原样存进 trap frame，
 * trap_return 时再恢复。本模型约定用户不得改写 tp，构造用户帧时
 * 填入 &hart_local（见 shared/demo.c）。
 * 后果（必须接受的限制）：
 *   用户态程序不能用 tp 做 TLS。本教学内核的用户态不需要 TLS。
 */
#ifndef MICRO_ARCH_RISCV_HART_H
#define MICRO_ARCH_RISCV_HART_H

#include "types.h"

struct hart_local {
    u64    hartid;
    u64    kernel_sp_top;   /* 当前线程内核栈顶（预留；运行时权威值在 sscratch） */
    void  *current;         /* 不透明：将来指向 sched 的 thread，arch 不解释它 */
};

/*
 * 内核 tp 的可信副本（定义在 hart_kernel.c）。
 *
 * trap.S 从 U-mode 陷入时必须把 tp 恢复成内核值：硬件不会替我们做这件事，
 * 而用户完全可以把 tp 改成任意值。若直接带着用户 tp 进 C，clock/sched 里
 * 形如 hart_local_get()->hartid 的解引用就会踩到用户挑选的地址，变成
 * S-mode 访存异常并打死整机。这里保存的值只由 hart_set() 写，用户态够不着。
 */
extern struct hart_local *hart_kernel_tp;

static inline void hart_set(struct hart_local *h)
{
    hart_kernel_tp = h;
    __asm__ volatile("mv tp, %0" : : "r"(h) : "memory");
}

static inline struct hart_local *hart_local_get(void)
{
    struct hart_local *h;
    __asm__ volatile("mv %0, tp" : "=r"(h) : );
    return h;
}

/* trap.S 在调用 trap_handler 前用这份副本恢复内核 tp（用户 tp 仍在帧里）。 */
extern struct hart_local *hart_kernel_tp;

#endif /* MICRO_ARCH_RISCV_HART_H */
