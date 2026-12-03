#ifndef KERNEL_PROC_USER_H
#define KERNEL_PROC_USER_H

#include <stdint.h>

#define USER_BASE 0x40000000UL
#define USER_HEAP_BASE 0x40080000UL
#ifdef PLATFORM_ZYNQ
/* 保留 ARM 原栈顶虚拟地址；VMA 只映射最顶的一页。 */
#define USER_STACK_TOP 0x40200000UL
#define USER_HEAP_LIMIT (USER_STACK_TOP - 0x100000UL)
#else
/* 最高一页为栈，其下保留一整页 guard。 */
#define USER_STACK_TOP 0x40100000UL
#define USER_HEAP_LIMIT (USER_STACK_TOP - 0x2000UL)
#endif
#define TRAP_FRAME_SIZE 288UL

void user_hello_init(void);
void user_fork_init(void);
void user_fault_init(void);
void user_init_init(void);
void user_install_bin(void);
void forkret(void);
#ifdef MONO_VERIFY
void user_lifecycle_selftest(void);
#endif
struct proc *proc_fork(void);

/* 按名字加载内嵌用户程序；成功返回 0，失败返回负的 OS_* 错误码。 */
int user_exec_current(const char *name);
int user_exec_args(const char *name, unsigned argc, const char *const *argv);

#endif
