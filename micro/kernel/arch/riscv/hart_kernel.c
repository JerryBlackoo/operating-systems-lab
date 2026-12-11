#include "hart.h"

/*
 * hart_kernel_tp — 内核 tp 的可信副本。
 *
 * hart_set() 在建立 tp 不变量时顺手写一份到这里；trap.S 从 U-mode 陷入后
 * 用它把 tp 恢复成内核值。为什么必须有这份副本：陷入那一刻硬件只保存 CSR，
 * 不会保存/恢复任意 GPR，用户可以把 tp 改成任何值，内核不能拿它做解引用。
 *
 * 放在独立的 TU 里，是因为它要被 trap.S 以 .extern 引用，而单模块 demo
 * （shared/demo.c 建立自己的 demo_hart）和正式镜像（kernel/boot/boot.c 建立
 * boot_hart）各自定义自己的 hart_local 实例，互不相干。
 */
struct hart_local *hart_kernel_tp;
