#ifndef KERNEL_MM_TRAP_VM_H
#define KERNEL_MM_TRAP_VM_H

#include <stdint.h>

/* 每进程驻留堆页上限；fork 后的子进程也必须满足该上限。 */
#define USER_PAGE_LIMIT 48

extern int page_fault_count;
extern int evict_count;

/* 处理一次用户页故障；返回 1 表示已处理，0 表示非法访问。 */
int vm_handle_fault(uint64_t va, int write, int exec);
void vm_stats_print(void);

struct proc;
/* Drop this address space's backing pages (no-op on ARM). */
void vm_swap_release(const struct proc *p);

/* 释放 [start, end) 区间内的用户页与交换槽位（非 RISC-V 架构为空实现）。 */
void vm_release_range(uint64_t pagetable, uint64_t start, uint64_t end);

/* Duplicate backing page for fork; 1=copied, 0=absent, -1=conflicting destination. */
int vm_swap_clone(const struct proc *src, uint64_t va, const struct proc *dst);
#if defined(MONO_VERIFY) && !defined(PLATFORM_ZYNQ)
unsigned vm_swap_lookup_count(void);
#endif

#endif
