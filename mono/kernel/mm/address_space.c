#include "mm/address_space.h"

#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/heap.h"
#include "memory/memory.h"
#include "mm/trap_vm.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"
#include "shared/abi/syscall.h"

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
                       const void *src, uint64_t size, uint64_t offset)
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
        memcpy((uint8_t *)dest + offset, src, (size_t)size);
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

static int prepare_stack(struct mm_struct *mm, unsigned argc, const char *const *argv)
{
    if (argc > EXEC_ARG_MAX) return -1;
    uintptr_t pointers[EXEC_ARG_MAX + 1];
    pointers[argc] = 0;
    uint64_t sp = USER_STACK_TOP;
    uint64_t base = USER_STACK_TOP - PAGE_SIZE;
    uint8_t *stack = (uint8_t *)(uintptr_t)vm_translate(mm->root, base);
    for (unsigned i = argc; i > 0; --i) {
        uint64_t len = strlen(argv[i - 1]) + 1;
        if (len > EXEC_ARG_BYTES) return -1;
        sp -= len;
        memcpy(stack + (sp - base), argv[i - 1], len);
        pointers[i - 1] = (uintptr_t)sp;
    }
    sp = (sp - (argc + 1) * sizeof(uintptr_t)) & ~15ULL;
    if (sp < base) return -1;
    memcpy(stack + (sp - base), pointers, (argc + 1) * sizeof(uintptr_t));
    mm->argc = argc;
    mm->argv = mm->initial_sp = sp;
    return 0;
}

struct mm_struct *mm_create(const void *image, uint64_t size, unsigned argc,
                            const char *const *argv, int *error)
{
    struct elf_layout layout;
    if (elf_parse(image, size, &layout) != 0) {
        *error = OS_ENOEXEC;
        return 0;
    }
    *error = OS_ENOMEM;
    struct mm_struct *mm = new_space();
    if (!mm) return 0;
    mm->entry = layout.entry;
    mm->areas[MM_HEAP] = (struct vm_area){USER_HEAP_BASE, USER_HEAP_BASE,
                                         VM_READ | VM_WRITE | VM_USER};
    mm->areas[MM_STACK] = (struct vm_area){USER_STACK_TOP - PAGE_SIZE, USER_STACK_TOP,
                                          VM_READ | VM_WRITE | VM_USER};

    for (unsigned i = 0; i < layout.n; ++i) {
        const struct elf_segment *s = &layout.segments[i];
        struct vm_area *area = &mm->areas[i];
        *area = (struct vm_area){s->va & ~(PAGE_SIZE - 1),
                                 round_page(s->va + s->memsz), s->perm};
        for (uint64_t va = area->start; va < area->end; va += PAGE_SIZE) {
            uint64_t first = va < s->va ? s->va : va;
            uint64_t end = va + PAGE_SIZE;
            if (end > s->va + s->filesz) end = s->va + s->filesz;
            uint64_t len = end > first ? end - first : 0;
            const void *src = len ? (const uint8_t *)image + s->offset + first - s->va : 0;
            if (map_private(mm->root, va, s->perm, src, len, first - va) != 0) {
                mm_destroy(mm);
                return 0;
            }
        }
    }
    if (map_private(mm->root, USER_STACK_TOP - PAGE_SIZE, mm->areas[MM_STACK].perm,
                    0, 0, 0) != 0) {
        mm_destroy(mm);
        return 0;
    }
    if (prepare_stack(mm, argc, argv) != 0) {
        *error = OS_EINVAL;
        mm_destroy(mm);
        return 0;
    }
    sync_instruction_stream();
    *error = 0;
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
            if (!(perm & VM_USER) || pmm_page_get(pa) != 0) {
                return -1;
            }
            if (vm_map(mm->root, va, pa, (int)(perm & ~VM_WRITE)) != 0) {
                pmm_free_page(pa);
                return -1;
            }
            dst->heap_pages += i == MM_HEAP;
        }
    }
    KASSERT(dst->heap_pages <= USER_PAGE_LIMIT);
    /* No more allocation may fail. Until here all failure paths leave parent
     * PTEs untouched and drop just the child's mapping references. */
    for (unsigned i = 0; i < MM_REGIONS; ++i) {
        const struct vm_area *area = &src->mm->areas[i];
        for (uint64_t va = area->start; va < area->end; va += PAGE_SIZE) {
            uint64_t pa;
            unsigned perm;
            if (vm_lookup(src->pagetable, va, &pa, &perm) && (perm & VM_WRITE)) {
                KASSERT(vm_replace_page(src->pagetable, va, pa, pa, perm & ~VM_WRITE) == 0);
            }
        }
    }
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
    if (top < old) {
        vm_release_range(p, top, old);
    }
    heap->end = top;
    return 0;
}
