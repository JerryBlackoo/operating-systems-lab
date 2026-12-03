#include "mm/trap_vm.h"
#include "mm/address_space.h"

#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"

#ifndef PLATFORM_ZYNQ

/* One persistent slot per (process slot, heap page). Payloads never move.
 * Owner PID protects reuse of a PCB slot. Clearing the bitmap is sufficient;
 * a payload can only be read after publication through swap_save(). */
#define HEAP_PAGES ((USER_HEAP_LIMIT - USER_HEAP_BASE) / PAGE_SIZE)
#define SWAP_WORDS ((HEAP_PAGES + 63) / 64)

struct swap_row {
    int owner_pid;
    uint64_t valid[SWAP_WORDS];
    uint8_t data[HEAP_PAGES][PAGE_SIZE];
};

static struct swap_row swap_area[MAX_PROCS];
static uint64_t evict_cursor = USER_HEAP_BASE;
#ifdef MONO_VERIFY
static unsigned swap_lookup_count;
unsigned vm_swap_lookup_count(void) { return swap_lookup_count; }
#endif

int page_fault_count;
int evict_count;

static int swap_page_index(uint64_t va)
{
    if (va < USER_HEAP_BASE || va >= USER_HEAP_LIMIT || (va & (PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    return (int)((va - USER_HEAP_BASE) / PAGE_SIZE);
}

static struct swap_row *swap_row_for(const struct proc *p)
{
    return &swap_area[proc_slot_index(p)];
}

static uint8_t *swap_lookup(const struct proc *p, int index)
{
    if (index < 0) {
        return 0;
    }
#ifdef MONO_VERIFY
    swap_lookup_count++;
#endif
    struct swap_row *row = swap_row_for(p);
    uint64_t bit = 1ULL << ((unsigned)index % 64);
    return row->owner_pid == p->pid && (row->valid[(unsigned)index / 64] & bit) != 0
        ? row->data[index] : 0;
}

static void swap_drop(const struct proc *p, int index)
{
    struct swap_row *row = swap_row_for(p);
    if (index >= 0 && row->owner_pid == p->pid) {
        row->valid[(unsigned)index / 64] &= ~(1ULL << ((unsigned)index % 64));
    }
}

static int swap_save(const struct proc *p, int index, const void *data)
{
    if (index < 0) {
        return -1;
    }
    struct swap_row *row = swap_row_for(p);
    if (row->owner_pid != p->pid) {
        memset(row->valid, 0, sizeof(row->valid));
        row->owner_pid = p->pid;
    }
    unsigned word = (unsigned)index / 64;
    uint64_t bit = 1ULL << ((unsigned)index % 64);
    if ((row->valid[word] & bit) != 0) {
        return -1;
    }
    memcpy(row->data[index], data, PAGE_SIZE);
    row->valid[word] |= bit;
    return 0;
}

static int evict_proc_page(struct proc *p, uint64_t start, int skip_pid,
                           uint64_t skip_va)
{
    uint64_t heap_end;

    if (p == 0 || p->mm == 0 || p->mm->areas[MM_HEAP].end <= USER_HEAP_BASE) {
        return 0;
    }
    if (p->state == PROC_UNUSED || p->state == PROC_NEW || p->state == PROC_ZOMBIE) {
        return 0;
    }
    heap_end = p->mm->areas[MM_HEAP].end;
    if (heap_end > USER_STACK_TOP - PAGE_SIZE) {
        heap_end = USER_STACK_TOP - PAGE_SIZE;
    }
    for (uint64_t va = start; va < heap_end; va += PAGE_SIZE) {
        uint64_t pa = vm_translate(p->pagetable, va);

        if (pa == 0 || (p->pid == skip_pid && va == skip_va)) {
            continue;
        }
        if (swap_save(p, swap_page_index(va), (void *)(uintptr_t)pa) != 0) {
            return 0;
        }
        vm_unmap(p->pagetable, va);
        pmm_free_page(pa);
        if (p->heap_pages > 0) {
            p->heap_pages--;
        }
        evict_count++;
        p->vm_evict_count++;
        evict_cursor = va + PAGE_SIZE;
        return 1;
    }
    return 0;
}

static int evict_scan(uint64_t start)
{
    for (int i = 0; i < MAX_PROCS; i++) {
        if (evict_proc_page(proc_at(i), start, -1, 0) != 0) {
            return 1;
        }
    }
    return 0;
}

static int evict_one(void)
{
    if (evict_scan(evict_cursor) != 0) {
        return 1;
    }
    evict_cursor = USER_HEAP_BASE;
    return evict_scan(USER_HEAP_BASE);
}

/* 常驻页上限必须由当前进程自己让出页面：全局驱逐可能换出别的进程，
 * 当前进程的 heap_pages 不会下降，上限就失效了。 */
static int evict_current_page(uint64_t skip_va)
{
    if (current == 0) {
        return 0;
    }
    if (evict_proc_page(current, evict_cursor, current->pid, skip_va) != 0) {
        return 1;
    }
    evict_cursor = USER_HEAP_BASE;
    return evict_proc_page(current, USER_HEAP_BASE, current->pid, skip_va);
}

static uint64_t fault_frame(void)
{
    uint64_t page = pmm_alloc_page();
    if (page == 0 && evict_current_page(0) != 0) {
        page = pmm_alloc_page();
    }
    if (page == 0 && evict_one() != 0) {
        page = pmm_alloc_page();
    }
    return page;
}

int vm_handle_fault(uint64_t va, int write, int exec)
{
    if (current == 0 || current->mm == 0) {
        return 0;
    }

    page_fault_count++;
    current->vm_fault_count++;
    const struct vm_area *area = mm_find_area(current->mm, va);
    if (!area || exec || (write && !(area->perm & VM_WRITE))) {
        return 0;
    }
    va &= ~(PAGE_SIZE - 1);
    int index = swap_page_index(va);
    int is_heap = area == &current->mm->areas[MM_HEAP] && index >= 0;
    if ((!is_heap && area != &current->mm->areas[MM_STACK]) ||
        vm_translate(current->pagetable, va) != 0) {
        return 0;
    }

    /* At the resident limit evict a different heap page. Its slot is distinct
     * from this fault's backing slot, so no global space check is needed. */
    uint8_t *backing = is_heap ? swap_lookup(current, index) : 0;
    if (is_heap && current->heap_pages >= USER_PAGE_LIMIT && evict_current_page(0) == 0) {
        return 0;
    }
    uint64_t page = fault_frame();
    if (page == 0) {
        return 0;
    }
    if (backing != 0) {
        memcpy((void *)(uintptr_t)page, backing, PAGE_SIZE);
    } else {
        memset((void *)(uintptr_t)page, 0, PAGE_SIZE);
    }
    if (vm_map(current->pagetable, va, page, VM_READ | VM_WRITE | VM_USER) != 0) {
        pmm_free_page(page);
        return 0;
    }
    if (is_heap) {
        /* Drop the previous image only after the mapping was installed. */
        swap_drop(current, index);
        current->heap_pages++;
    }
    return 1;
}

void vm_stats_print(void)
{
    if (current != 0 &&
        (current->vm_fault_count > 0 || current->vm_evict_count > 0)) {
        kprintf("[vm] faults=%d evictions=%d\n",
                current->vm_fault_count, current->vm_evict_count);
    }
}

void vm_swap_release(const struct proc *p)
{
    struct swap_row *row = swap_row_for(p);
    if (row->owner_pid == p->pid) {
        memset(row->valid, 0, sizeof(row->valid));
    }
}

void vm_release_range(struct proc *p, uint64_t start, uint64_t end)
{
    uint64_t pagetable = p->pagetable;

    if (start < USER_HEAP_BASE) {
        start = USER_HEAP_BASE;
    }
    if (end > USER_HEAP_LIMIT) {
        end = USER_HEAP_LIMIT;
    }
    if (start >= end) {
        return;
    }
    start = (start + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t pa = vm_translate(pagetable, va);
        if (pa != 0) {
            vm_unmap(pagetable, va);
            pmm_free_page(pa);
            if (p != 0 && p->heap_pages > 0) {
                p->heap_pages--;
            }
        }
        if (p != 0) {
            swap_drop(p, swap_page_index(va));
        }
    }
}

int vm_swap_clone(const struct proc *src, uint64_t va, const struct proc *dst)
{
    int index = swap_page_index(va);
    uint8_t *data = swap_lookup(src, index);
    if (data == 0) {
        return 0;
    }
    return swap_save(dst, index, data) == 0 ? 1 : -1;
}

#else

int page_fault_count;
int evict_count;

int vm_handle_fault(uint64_t va, int write, int exec)
{
    (void)va;
    (void)write;
    (void)exec;
    return 0;
}

void vm_stats_print(void)
{
}

void vm_swap_release(const struct proc *p)
{
    (void)p;
}

void vm_release_range(struct proc *p, uint64_t start, uint64_t end)
{
    (void)p;
    (void)start;
    (void)end;
}

int vm_swap_clone(const struct proc *src, uint64_t va, const struct proc *dst)
{
    (void)src;
    (void)va;
    (void)dst;
    return 0;
}

#endif
