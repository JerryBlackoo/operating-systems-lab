/* Exercise the real PMM with controllable interrupt state, without QEMU. */
#include "memory/memory.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint64_t irq_enabled = 1;
uint64_t arch_intr_save(void) { uint64_t prev = irq_enabled; irq_enabled = 0; return prev; }
void arch_intr_restore(uint64_t prev) { irq_enabled = prev; }
_Noreturn void arch_halt(void) { abort(); }
void console_write(const char *text) { (void)text; }
void console_write_hex(uint64_t n) { (void)n; }
void console_write_dec(uint64_t n) { (void)n; }

int main(void)
{
    const uint64_t first = PHYS_MEM_BASE + 3 * PAGE_SIZE;
    const uint64_t last = PHYS_MEM_BASE + PHYS_MEM_SIZE - PAGE_SIZE;
    const uint64_t pages = PHYS_MEM_SIZE / PAGE_SIZE - 3;
    memory_init();
    assert(pmm_free_page_count() == pages);

    pmm_free_page(PHYS_MEM_BASE);
    assert(pmm_free_page_count() == pages);
    pmm_free_pages(PHYS_MEM_BASE + 2 * PAGE_SIZE, 2);
    pmm_free_pages(last, UINT64_MAX);
    pmm_free_page(last + 1);
    assert(pmm_free_page_count() == pages);
    assert(pmm_alloc_pages_aligned(UINT64_MAX, 1) == 0);
    assert(pmm_alloc_pages_aligned(1, UINT64_MAX) == 0);
    assert(pmm_alloc_pages(pages + 1) == 0);
    assert(irq_enabled == 1);

    uint64_t block = pmm_alloc_pages(pages);
    assert(block == first);
    assert(pmm_alloc_page() == 0 && pmm_free_page_count() == 0);
    pmm_free_page(last);
    pmm_free_page(last);
    assert(pmm_free_page_count() == 1);
    assert(pmm_alloc_page() == last);
    pmm_free_pages(block, pages);
    assert(pmm_free_page_count() == pages);

    uint64_t alignment = 7;
    uint64_t a = pmm_alloc_pages_aligned(3, alignment);
    assert(a && (a - PHYS_MEM_BASE) / PAGE_SIZE % alignment == 0);
    uint64_t b = pmm_alloc_pages_aligned(3, alignment);
    assert(b >= a + 3 * PAGE_SIZE);
    pmm_free_pages(a, 4); /* includes a genuinely free page: reject atomically */
    assert(pmm_free_page_count() == pages - 6);
    pmm_free_pages(a, 3);
    pmm_free_pages(b, 3);

    struct pmm_page_info info;
    assert(pmm_page_query(PHYS_MEM_BASE, &info) == 0 && info.kind == PMM_PAGE_RESERVED);
    assert(pmm_page_get(PHYS_MEM_BASE) == -1);
    uint64_t pair = pmm_alloc_pages(2);
    assert(pair && pmm_page_get(pair) == 0);
    assert(pmm_page_query(pair, &info) == 0 && info.refs == 2);
    assert(pmm_page_set_kind(pair, PMM_PAGE_HEAP) == -1);
    pmm_free_pages(pair, 2);
    assert(pmm_free_page_count() == pages - 1);
    assert(pmm_page_get(pair + PAGE_SIZE) == -1);
    pmm_free_pages(pair, 2); /* invalid second page cannot release the first */
    assert(pmm_page_query(pair, &info) == 0 && info.refs == 1);
    assert(pmm_page_set_kind(pair, PMM_PAGE_HEAP) == 0);
    assert(pmm_page_get(pair) == -1);
    pmm_free_page(pair);
    assert(pmm_page_query(pair, &info) == 0 && info.kind == PMM_PAGE_FREE);

    irq_enabled = 0;
    uint64_t final_page = pmm_alloc_page();
    assert(final_page >= first && final_page <= last);
    pmm_free_page(final_page);
    assert(irq_enabled == 0);
    assert(pmm_free_page_count() == pages && irq_enabled == 0);
    puts("PASS: PMM reserved/range/exhaustion/alignment/IRQ");
    return 0;
}
