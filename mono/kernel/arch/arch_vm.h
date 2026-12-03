#ifndef KERNEL_ARCH_ARCH_VM_H
#define KERNEL_ARCH_ARCH_VM_H

#include <stdint.h>

void arch_vm_init(void);
uint64_t arch_vm_kernel_pagetable(void);
uint64_t arch_vm_new(void);
int arch_vm_map(uint64_t pagetable, uint64_t va, uint64_t pa, int perm);
int arch_vm_replace_page(uint64_t pt, uint64_t va, uint64_t expected, uint64_t pa, unsigned perm);
int arch_vm_set_young(uint64_t pt, uint64_t va, int young);
void arch_vm_unmap(uint64_t pagetable, uint64_t va);
int arch_vm_lookup(uint64_t pagetable, uint64_t va, uint64_t *pa, unsigned *perm);
void arch_vm_switch(uint64_t pagetable);
void arch_vm_free(uint64_t pagetable);
unsigned arch_vm_table_pages(uint64_t pt);
int arch_vm_enabled(void);

#endif
