#ifndef KERNEL_MM_ADDRESS_SPACE_H
#define KERNEL_MM_ADDRESS_SPACE_H

#include <stdint.h>
#include "mm/elf.h"

enum vm_region {
    MM_HEAP = ELF_LOAD_MAX,
    MM_STACK,
    MM_REGIONS
};

struct vm_area {
    uint64_t start, end; /* half-open range; only heap end may be unaligned */
    unsigned perm;
};

struct mm_struct {
    uint64_t root, entry, initial_sp, argv;
    unsigned argc, fork_shared_pages;
    struct vm_area areas[MM_REGIONS];
};

struct proc;
struct mm_struct *mm_create(const void *image, uint64_t size, unsigned argc,
                            const char *const *argv, int *error);
int mm_clone(const struct proc *src, struct proc *dst);
void mm_destroy(struct mm_struct *mm);
int mm_resize_heap(struct proc *p, uint64_t top);
const struct vm_area *mm_find_area(const struct mm_struct *mm, uint64_t addr);
void mm_switch_proc(struct proc *p, struct mm_struct *mm);

#endif
