#include "mm/address_space.h"

#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/heap.h"
#include "memory/memory.h"
#include "mm/trap_vm.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"

static uint64_t round_page(uint64_t len)
{
    return (len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static struct mm_struct *new_space(void)
{
    struct mm_struct *mm = kcalloc(1, sizeof(*mm));
    if (mm) {
        mm->root = vm_new();
        if (!mm->root) {
            KASSERT(kfree(mm) == 0);
            return 0;
        }
    }
    return mm;
}

static int map_private(uint64_t pt, uint64_t va, unsigned perm,
                       const void *src, uint64_t size)
{
    uint64_t page = pmm_alloc_page();
    if (!page) {
        return -1;
    }
    void *dest = (void *)(uintptr_t)page;
    if (size != PAGE_SIZE) {
        memset(dest, 0, PAGE_SIZE);
    }
    if (size) {
        memcpy(dest, src, (size_t)size);
    }
    if (vm_map(pt, va, page, (int)perm) != 0) {
        pmm_free_page(page);
        return -1;
    }
    return 0;
}

static void unmap_private(uint64_t pt, uint64_t start, uint64_t end)
{
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t pa;
        unsigned perm;
        if (vm_lookup(pt, va, &pa, &perm) && (perm & VM_USER)) {
            vm_unmap(pt, va);
            pmm_free_page(pa);
        }
    }
}

static void sync_instruction_stream(void)
{
#ifndef PLATFORM_ZYNQ
    __asm__ volatile("fence.i" ::: "memory");
#endif
    /* ARM invalidates the I-cache at arm_enter_user. */
}

struct mm_struct *mm_create(const void *image, uint64_t size)
{
    if (!image || !size || size > USER_HEAP_BASE - USER_BASE) {
        return 0;
    }
    struct mm_struct *mm = new_space();
    if (!mm) {
        return 0;
    }
    mm->areas[MM_IMAGE] = (struct vm_area){USER_BASE, USER_BASE + round_page(size),
                                          VM_READ | VM_WRITE | VM_EXEC | VM_USER};
    mm->areas[MM_HEAP] = (struct vm_area){USER_HEAP_BASE, USER_HEAP_BASE,
                                         VM_READ | VM_WRITE | VM_USER};
    mm->areas[MM_STACK] = (struct vm_area){USER_STACK_TOP - PAGE_SIZE, USER_STACK_TOP,
                                          VM_READ | VM_WRITE | VM_USER};

    for (uint64_t offset = 0; offset < size; offset += PAGE_SIZE) {
        uint64_t left = size - offset;
        if (map_private(mm->root, USER_BASE + offset, mm->areas[MM_IMAGE].perm,
                        (const uint8_t *)image + offset,
                        left < PAGE_SIZE ? left : PAGE_SIZE) != 0) {
            mm_destroy(mm);
            return 0;
        }
    }
    if (map_private(mm->root, USER_STACK_TOP - PAGE_SIZE, mm->areas[MM_STACK].perm,
                    0, 0) != 0) {
        mm_destroy(mm);
        return 0;
    }
    sync_instruction_stream();
    return mm;
}

int mm_clone(const struct proc *src, struct proc *dst)
{
    struct mm_struct *mm = new_space();
    if (!mm) {
        return -1;
    }
    mm_switch_proc(dst, mm);
    dst->heap_pages = 0;
    for (unsigned i = 0; i < MM_REGIONS; ++i) {
        struct vm_area area = src->mm->areas[i];
        mm->areas[i] = area;
        for (uint64_t va = area.start; va < area.end; va += PAGE_SIZE) {
            uint64_t pa;
            unsigned perm;
            if (!vm_lookup(src->pagetable, va, &pa, &perm)) {
                if (i == MM_HEAP && vm_swap_clone(src, va, dst) < 0) {
                    return -1;
                }
                continue;
            }
            if (!(perm & VM_USER) || map_private(mm->root, va, perm,
                                                  (const void *)(uintptr_t)pa, PAGE_SIZE) != 0) {
                return -1;
            }
            dst->heap_pages += i == MM_HEAP;
        }
    }
#ifndef PLATFORM_ZYNQ
    KASSERT(dst->heap_pages <= USER_PAGE_LIMIT);
#endif
    sync_instruction_stream();
    return 0;
}

void mm_destroy(struct mm_struct *mm)
{
    if (!mm) {
        return;
    }
    for (unsigned i = 0; i < MM_REGIONS; ++i) {
        unmap_private(mm->root, mm->areas[i].start, mm->areas[i].end);
    }
    vm_free(mm->root);
    KASSERT(kfree(mm) == 0);
}

const struct vm_area *mm_find_area(const struct mm_struct *mm, uint64_t addr)
{
    if (mm) {
        for (unsigned i = 0; i < MM_REGIONS; ++i) {
            if (addr >= mm->areas[i].start && addr < mm->areas[i].end) {
                return &mm->areas[i];
            }
        }
    }
    return 0;
}

void mm_switch_proc(struct proc *p, struct mm_struct *mm)
{
    p->mm = mm;
    p->pagetable = mm ? mm->root : vm_kernel_pagetable();
}

int mm_resize_heap(struct proc *p, uint64_t top)
{
    if (!p->mm || top < USER_HEAP_BASE || top > USER_HEAP_LIMIT) {
        return -1;
    }
    struct vm_area *heap = &p->mm->areas[MM_HEAP];
    uint64_t old = heap->end;
#ifdef PLATFORM_ZYNQ
    /* Until ARM abort handling in G19, commit anonymous pages eagerly. On OOM
     * erase only the pages made by this request, leaving the previous break. */
    if (top > old) {
        uint64_t start = round_page(old);
        for (uint64_t va = start; va < top; va += PAGE_SIZE) {
            if (map_private(p->pagetable, va, heap->perm, 0, 0) != 0) {
                unmap_private(p->pagetable, start, va);
                return -1;
            }
        }
    } else if (top < old) {
        unmap_private(p->pagetable, round_page(top), old);
    }
    p->heap_pages = (int)((round_page(top) - USER_HEAP_BASE) / PAGE_SIZE);
#else
    if (top < old) {
        vm_release_range(p, top, old);
    }
#endif
    heap->end = top;
    return 0;
}
