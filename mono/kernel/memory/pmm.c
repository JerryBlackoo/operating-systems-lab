#include "memory/memory.h"

#include "arch.h"
#include "console.h"
#include "trace/trace.h"

#define PAGE_COUNT (PHYS_MEM_SIZE / PAGE_SIZE)

extern char __kernel_end[];

static struct phys_mem_range ram = {
    .start = PHYS_MEM_BASE,
    .end = PHYS_MEM_BASE + PHYS_MEM_SIZE,
};

/* 1 bit = 1 页，128 MiB / 4 KiB / 8 = 4 KiB 位图，放在内核 BSS 中。 */
static uint8_t page_bitmap[(PAGE_COUNT + 7) / 8];
static struct pmm_page_info metadata[PAGE_COUNT];
static uint64_t free_pages;
static uint64_t alloc_hint;
static uint64_t reserved_pages;

#ifdef MONO_VERIFY
static int test_budget = -1;
static unsigned test_attempts;

void pmm_test_begin(int budget)
{
    test_budget = budget;
    test_attempts = 0;
}

unsigned pmm_test_end(void)
{
    test_budget = -1;
    return test_attempts;
}

static int allocation_permitted(void)
{
    if (test_budget >= 0 && test_attempts >= (unsigned)test_budget) {
        return 0;
    }
    test_attempts++;
    return 1;
}
#else
#define allocation_permitted() 1
#endif

static int page_used(uint64_t index)
{
    return (page_bitmap[index / 8] >> (index % 8)) & 1;
}

static void page_mark_used(uint64_t index)
{
    page_bitmap[index / 8] |= (uint8_t)(1u << (index % 8));
    metadata[index].refs = 1;
    metadata[index].kind = PMM_PAGE_GENERAL;
}

static void page_mark_free(uint64_t index)
{
    page_bitmap[index / 8] &= (uint8_t)~(1u << (index % 8));
    metadata[index].refs = 0;
    metadata[index].kind = PMM_PAGE_FREE;
}

void memory_init(void)
{
    uint64_t kernel_end = (uintptr_t)__kernel_end;
    uint64_t reserved_bytes;

    if (kernel_end < ram.start || kernel_end > ram.end) {
        console_write("[mem] kernel image does not fit in recorded RAM\n");
        arch_halt();
    }

    /* [RAM 起点, 内核结束) 全部保留，位图本身也在内核 BSS 内。 */
    reserved_bytes = kernel_end - ram.start;
    reserved_bytes = (reserved_bytes + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    reserved_pages = reserved_bytes / PAGE_SIZE;
    const uint64_t full_bytes = reserved_pages / 8;
    const unsigned tail = (unsigned)(reserved_pages % 8);
    for (uint64_t i = 0; i < sizeof(page_bitmap); i++) {
        page_bitmap[i] = i < full_bytes ? UINT8_MAX :
                         i == full_bytes ? (uint8_t)((1u << tail) - 1u) : 0;
    }

    for (uint64_t i = 0; i < PAGE_COUNT; ++i) {
        metadata[i].kind = i < reserved_pages ? PMM_PAGE_RESERVED : PMM_PAGE_FREE;
        metadata[i].refs = 0;
    }
    free_pages = PAGE_COUNT - reserved_pages;
    alloc_hint = reserved_pages;

    console_write("[mem] physical memory: ");
    console_write_hex(ram.start);
    console_write(" - ");
    console_write_hex(ram.end);
    console_write(" (");
    console_write_dec(PHYS_MEM_SIZE / (1024UL * 1024UL));
    console_write(" MiB)\n");
    console_write("[mem] kernel ends at ");
    console_write_hex(ram.start + reserved_pages * PAGE_SIZE);
    console_write(", page allocator ready with ");
    console_write_dec(free_pages);
    console_write(" free pages\n");
}

const struct phys_mem_range *memory_phys_range(void)
{
    return &ram;
}

/* 调用者需已关中断。从 from 开始找一页空闲页并标记占用。 */
static uint64_t alloc_page_from(uint64_t from)
{
    for (uint64_t i = from; i < PAGE_COUNT; i++) {
        if (!page_used(i)) {
            page_mark_used(i);
            free_pages--;
            alloc_hint = i + 1;
            return ram.start + i * PAGE_SIZE;
        }
    }
    return 0;
}

uint64_t pmm_alloc_page(void)
{
    uint64_t started = trace_now();
    uint64_t flags = arch_intr_save();
    uint64_t page = 0;

    /* 对齐分配会跳过 alloc_hint 以下的空闲页；提示位扫描失败时回头补扫，
     * 避免「仍有空闲页却返回 0」。 */
    if (free_pages != 0 && allocation_permitted()) {
        page = alloc_page_from(alloc_hint);
        if (page == 0 && alloc_hint > reserved_pages) {
            page = alloc_page_from(reserved_pages);
        }
    }
    arch_intr_restore(flags);
    trace_end(TRACE_PMM, started, page ? 1 : 0);
    return page;
}

/* 调用者需已关中断。从 from 开始找 count 个连续空闲页并全部标记占用。 */
static uint64_t alloc_pages_from(uint64_t from, uint64_t count)
{
    uint64_t run = 0;
    uint64_t start = 0;

    for (uint64_t i = from; i < PAGE_COUNT; i++) {
        if (!page_used(i)) {
            if (run == 0) {
                start = i;
            }
            run++;
            if (run == count) {
                for (uint64_t j = start; j < start + count; j++) {
                    page_mark_used(j);
                }
                free_pages -= count;
                alloc_hint = start + count;
                return ram.start + start * PAGE_SIZE;
            }
        } else {
            run = 0;
        }
    }
    return 0;
}

uint64_t pmm_alloc_pages(uint64_t count)
{
    uint64_t started = trace_now();
    uint64_t flags;
    uint64_t page;

    if (count == 0 || count > PAGE_COUNT) {
        return 0;
    }
    /* 位图是「读-改-写」；关中断避免在 kmain 与缺页处理之间交错修改同一字节。 */
    flags = arch_intr_save();
    page = 0;
    if (count <= free_pages && allocation_permitted()) {
        page = alloc_pages_from(alloc_hint, count);
        if (page == 0 && alloc_hint > reserved_pages) {
            page = alloc_pages_from(reserved_pages, count);
        }
    }
    arch_intr_restore(flags);
    trace_end(TRACE_PMM, started, page ? count : 0);
    return page;
}

uint64_t pmm_alloc_pages_aligned(uint64_t count, uint64_t align_pages)
{
    uint64_t started = trace_now();
    uint64_t flags, start, limit, remainder;
    uint64_t page = 0;

    if (count == 0 || count > PAGE_COUNT || align_pages == 0) {
        return 0;
    }
    if (align_pages > PAGE_COUNT) {
        return 0;
    }
    if (align_pages == 1) {
        return pmm_alloc_pages(count);
    }

    flags = arch_intr_save();
    if (count > free_pages || !allocation_permitted()) {
        goto done;
    }
    limit = PAGE_COUNT - count;
    start = reserved_pages;
    for (;;) {
        uint64_t i = 0;
        remainder = (uint32_t)start % (uint32_t)align_pages;
        if (start > limit || (remainder != 0 && align_pages - remainder > limit - start)) {
            break;
        }
        if (remainder != 0) {
            start += align_pages - remainder;
        }
        while (i < count && !page_used(start + i)) {
            i++;
        }
        if (i == count) {
            for (uint64_t j = 0; j < count; j++) {
                page_mark_used(start + j);
            }
            free_pages -= count;
            if (start + count > alloc_hint) {
                alloc_hint = start + count;
            }
            page = ram.start + start * PAGE_SIZE;
            break;
        }
        /* No interval beginning before or at this occupied page can fit. */
        start += i + 1;
    }
done:
    arch_intr_restore(flags);
    trace_end(TRACE_PMM, started, page ? count : 0);
    return page;
}

static int page_index(uint64_t addr, uint64_t *index)
{
    if (addr < ram.start || addr >= ram.end || (addr & (PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    *index = (addr - ram.start) / PAGE_SIZE;
    return 0;
}

int pmm_page_get(uint64_t addr)
{
    uint64_t i;
    if (page_index(addr, &i) != 0) {
        return -1;
    }
    uint64_t flags = arch_intr_save();
    int ok = metadata[i].refs != 0 && metadata[i].refs < UINT16_MAX &&
             metadata[i].kind == PMM_PAGE_GENERAL;
    if (ok) {
        metadata[i].refs++;
    }
    arch_intr_restore(flags);
    return ok ? 0 : -1;
}

int pmm_page_query(uint64_t addr, struct pmm_page_info *out)
{
    uint64_t i;
    if (!out || page_index(addr, &i) != 0) {
        return -1;
    }
    uint64_t flags = arch_intr_save();
    *out = metadata[i];
    arch_intr_restore(flags);
    return 0;
}

int pmm_page_set_kind(uint64_t addr, enum pmm_page_kind kind)
{
    uint64_t i;
    if ((kind != PMM_PAGE_GENERAL && kind != PMM_PAGE_HEAP) ||
        page_index(addr, &i) != 0) {
        return -1;
    }
    uint64_t flags = arch_intr_save();
    int ok = metadata[i].refs == 1;
    if (ok) {
        metadata[i].kind = (uint8_t)kind;
    }
    arch_intr_restore(flags);
    return ok ? 0 : -1;
}

void pmm_free_pages(uint64_t page_addr, uint64_t count)
{
    uint64_t index, flags;

    if (count == 0 || page_index(page_addr, &index) != 0) {
        return;
    }
    flags = arch_intr_save();
    if (index < reserved_pages || count > PAGE_COUNT - index) {
        goto done;
    }
    /* Reject the entire invalid range, including ranges containing a free page. */
    for (uint64_t i = 0; i < count; i++) {
        if (metadata[index + i].refs == 0) {
            goto done;
        }
    }
    for (uint64_t i = 0; i < count; i++) {
        uint64_t slot = index + i;
        if (--metadata[slot].refs == 0) {
            page_mark_free(slot);
            free_pages++;
            if (slot < alloc_hint) {
                alloc_hint = slot;
            }
        }
    }
done:
    arch_intr_restore(flags);
}

void pmm_free_page(uint64_t page_addr)
{
    pmm_free_pages(page_addr, 1);
}

uint64_t pmm_free_page_count(void)
{
    uint64_t flags = arch_intr_save();
    uint64_t count = free_pages;
    arch_intr_restore(flags);
    return count;
}


void pmm_snapshot(uint64_t *free, uint64_t *longest)
{
    uint64_t flags = arch_intr_save();
    uint64_t run = 0, high = 0;
    for (uint64_t i = reserved_pages; i < PAGE_COUNT; ++i) {
        if (page_used(i)) run = 0;
        else if (++run > high) high = run;
    }
    *free = free_pages;
    *longest = high;
    arch_intr_restore(flags);
}
