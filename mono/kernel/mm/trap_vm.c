#include "mm/trap_vm.h"
#include "arch.h"
#include "mm/address_space.h"

#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"
#include "trace/trace.h"

/* One persistent slot per (process slot, heap page). Payloads never move.
 * Owner PID protects reuse of a PCB slot. Clearing the bitmap is sufficient;
 * a payload can only be read after publication through swap_save(). */
#define HEAP_PAGES ((USER_HEAP_LIMIT - USER_HEAP_BASE) / PAGE_SIZE)
#define SWAP_WORDS ((HEAP_PAGES + 31) / 32)

struct swap_row {
    int owner_pid;
    uint32_t valid[SWAP_WORDS];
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
static uint64_t zero_page;

void vm_fault_init(void)
{
    zero_page = pmm_alloc_page();
    KASSERT(zero_page != 0);
    memset((void *)(uintptr_t)zero_page, 0, PAGE_SIZE);
}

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
    uint32_t bit = 1u << ((unsigned)index % 32);
    return row->owner_pid == p->pid && (row->valid[(unsigned)index / 32] & bit) != 0
        ? row->data[index] : 0;
}

static void swap_drop(const struct proc *p, int index)
{
    struct swap_row *row = swap_row_for(p);
    if (index >= 0 && row->owner_pid == p->pid) {
        row->valid[(unsigned)index / 32] &= ~(1u << ((unsigned)index % 32));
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
    unsigned word = (unsigned)index / 32;
    uint32_t bit = 1u << ((unsigned)index % 32);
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
        int young = vm_set_young(p->pagetable, va, 0);
        if (young != 0) {
            continue; /* Clock gives recently accessed pages a second chance. */
        }
        uint64_t started = trace_now();
        if (pa != zero_page && swap_save(p, swap_page_index(va), (void *)(uintptr_t)pa) != 0) {
            return 0;
        }
        vm_unmap(p->pagetable, va);
        pmm_free_page(pa);
        if (p->heap_pages > 0) {
            p->heap_pages--;
        }
        trace_end(TRACE_SWAPOUT, started, pa != zero_page ? PAGE_SIZE : 0);
        evict_count++;
        p->vm_evict_count++;
        evict_cursor = va + PAGE_SIZE;
        return 1;
    }
    return 0;
}

static int evict_scan(uint64_t start, int skip_pid, uint64_t skip_va)
{
    for (int i = 0; i < MAX_PROCS; i++) {
        if (evict_proc_page(proc_at(i), start, skip_pid, skip_va) != 0) {
            return 1;
        }
    }
    return 0;
}

static int evict_one(uint64_t skip_va)
{
    if (evict_scan(evict_cursor, current->pid, skip_va) != 0) {
        return 1;
    }
    evict_cursor = USER_HEAP_BASE;
    return evict_scan(USER_HEAP_BASE, current->pid, skip_va) ||
           evict_scan(USER_HEAP_BASE, current->pid, skip_va);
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
    return evict_proc_page(current, USER_HEAP_BASE, current->pid, skip_va) ||
           evict_proc_page(current, USER_HEAP_BASE, current->pid, skip_va);
}

static uint64_t fault_frame(uint64_t skip_va)
{
    uint64_t page = pmm_alloc_page();
    /* Evicting one shared mapping may not release the frame; bound retries. */
    for (unsigned i = 0; !page && i < MAX_PROCS * USER_PAGE_LIMIT; ++i) {
        if (!evict_current_page(skip_va) && !evict_one(skip_va)) {
            break;
        }
        page = pmm_alloc_page();
    }
    return page;
}

static int cow_write(uint64_t va, uint64_t old, unsigned perm)
{
    struct pmm_page_info info;
    if (pmm_page_query(old, &info) != 0 || info.kind != PMM_PAGE_GENERAL ||
        info.refs == 0) {
        return 0;
    }
    if (old != zero_page && info.refs == 1) {
        return vm_replace_page(current->pagetable, va, old, old, perm | VM_WRITE) == 0;
    }
    uint64_t page = fault_frame(va);
    if (!page) {
        return 0;
    }
    memcpy((void *)(uintptr_t)page, (const void *)(uintptr_t)old, PAGE_SIZE);
    if (perm & VM_EXEC) arch_sync_executable(page, PAGE_SIZE);
    if (vm_replace_page(current->pagetable, va, old, page, perm | VM_WRITE) != 0) {
        pmm_free_page(page);
        return 0;
    }
    pmm_free_page(old);
    return 1;
}

static int handle_fault(uint64_t va, int write, int exec)
{
    if (current == 0 || current->mm == 0) {
        return 0;
    }

    page_fault_count++;
    current->vm_fault_count++;
    const struct vm_area *area = mm_find_area(current->mm, va);
    unsigned access = exec ? VM_EXEC : write ? VM_WRITE : VM_READ;
    if (!area || !(area->perm & access)) {
        return 0;
    }
    va &= ~(PAGE_SIZE - 1);
    int index = swap_page_index(va);
    int is_heap = area == &current->mm->areas[MM_HEAP] && index >= 0;
    uint64_t pa;
    unsigned perm;
    if (vm_lookup(current->pagetable, va, &pa, &perm)) {
        if ((perm & (VM_USER | access)) == (VM_USER | access)) {
            return vm_set_young(current->pagetable, va, 1) == 0;
        }
        return write && (perm & (VM_USER | VM_READ | VM_WRITE)) == (VM_USER | VM_READ) &&
               cow_write(va, pa, perm);
    }
    if (exec || (!is_heap && area != &current->mm->areas[MM_STACK])) {
        return 0;
    }

    /* At the resident limit evict a different heap page. Its slot is distinct
     * from this fault's backing slot, so no global space check is needed. */
    uint8_t *backing = is_heap ? swap_lookup(current, index) : 0;
    if (is_heap && current->heap_pages >= USER_PAGE_LIMIT && evict_current_page(0) == 0) {
        return 0;
    }
    int shared_zero = !backing && !write;
    uint64_t page = shared_zero ? zero_page : fault_frame(0);
    if (page == 0) {
        return 0;
    }
    if (shared_zero) {
        if (pmm_page_get(page) != 0) {
            return 0;
        }
    } else if (backing != 0) {
        uint64_t started = trace_now();
        memcpy((void *)(uintptr_t)page, backing, PAGE_SIZE);
        trace_end(TRACE_SWAPIN, started, PAGE_SIZE);
    } else {
        memset((void *)(uintptr_t)page, 0, PAGE_SIZE);
    }
    if (vm_map(current->pagetable, va, page,
               (int)(area->perm & ~(shared_zero ? VM_WRITE : 0))) != 0) {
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

int vm_handle_fault(uint64_t va, int write, int exec)
{
    uint64_t started = trace_now();
    int ok = handle_fault(va, write, exec);
    trace_end(TRACE_FAULT, started, (uint64_t)ok);
    return ok;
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
