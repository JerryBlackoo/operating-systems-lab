#include "memory/heap.h"

#include "arch.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"

#define CLASS_MIN 5
#define CLASS_MAX 11
#define MAX_SLOTS (PAGE_SIZE >> CLASS_MIN)
#define ALIGNMENT 16
#define GUARD UINT32_C(0x92f45a17)

struct heap_page {
    struct heap_page *prev, *next;
    size_t large_size;
    size_t pages;
    unsigned shift, used, slots;
    uint16_t sizes[MAX_SLOTS]; /* 0 = slot unallocated */
};

#define DATA_OFFSET ((sizeof(struct heap_page) + ALIGNMENT - 1) & ~(size_t)(ALIGNMENT - 1))
_Static_assert(DATA_OFFSET + (1u << CLASS_MAX) <= PAGE_SIZE, "largest slab class must fit");
static struct heap_page *available[CLASS_MAX + 1 - CLASS_MIN];

static void link_page(struct heap_page *p)
{
    struct heap_page **head = &available[p->shift - CLASS_MIN];
    p->prev = 0;
    p->next = *head;
    if (*head) {
        (*head)->prev = p;
    }
    *head = p;
}

static void unlink_page(struct heap_page *p)
{
    if (p->prev) {
        p->prev->next = p->next;
    } else {
        available[p->shift - CLASS_MIN] = p->next;
    }
    if (p->next) {
        p->next->prev = p->prev;
    }
    p->prev = p->next = 0;
}

static struct heap_page *new_pages(size_t count)
{
    uint64_t addr = pmm_alloc_pages(count);
    if (!addr) {
        return 0;
    }
    if (pmm_page_set_kind(addr, PMM_PAGE_HEAP) != 0) {
        pmm_free_pages(addr, count);
        return 0;
    }
    struct heap_page *p = (struct heap_page *)(uintptr_t)addr;
    memset(p, 0, sizeof(*p));
    p->pages = count;
    return p;
}

static uint8_t *set_guard(uint8_t *ptr, size_t size)
{
    uint32_t guard = GUARD;
    memcpy(ptr + size, &guard, sizeof(guard));
    return ptr;
}

static int guard_valid(const uint8_t *ptr, size_t size)
{
    uint32_t guard;
    memcpy(&guard, ptr + size, sizeof(guard));
    return guard == GUARD;
}

void *kmalloc(size_t size)
{
    if (size == 0 || size > SIZE_MAX - DATA_OFFSET - sizeof(uint32_t)) {
        return 0;
    }
    unsigned shift = CLASS_MIN;
    while (shift <= CLASS_MAX && size + sizeof(uint32_t) > ((size_t)1 << shift)) {
        ++shift;
    }

    uint64_t flags = arch_intr_save();
    void *result = 0;
    if (shift > CLASS_MAX) {
        size_t need = DATA_OFFSET + size + sizeof(uint32_t);
        size_t count = 1 + (need - 1) / PAGE_SIZE;
        struct heap_page *p = new_pages(count);
        if (p) {
            p->large_size = size;
            result = set_guard((uint8_t *)p + DATA_OFFSET, size);
        }
    } else {
        struct heap_page *p = available[shift - CLASS_MIN];
        if (!p && (p = new_pages(1)) != 0) {
            p->shift = shift;
            p->slots = (unsigned)((PAGE_SIZE - DATA_OFFSET) >> shift);
            link_page(p);
        }
        if (p) {
            unsigned i = 0;
            while (i < p->slots && p->sizes[i] != 0) {
                ++i;
            }
            KASSERT(i < p->slots);
            p->sizes[i] = (uint16_t)size;
            if (++p->used == p->slots) {
                unlink_page(p);
            }
            result = set_guard((uint8_t *)p + DATA_OFFSET + ((size_t)i << shift), size);
        }
    }
    arch_intr_restore(flags);
    return result;
}

void *kcalloc(size_t n, size_t size)
{
    if (n == 0 || size > SIZE_MAX / n) {
        return 0;
    }
    void *p = kmalloc(n * size);
    if (p) {
        memset(p, 0, n * size);
    }
    return p;
}

int kfree(void *ptr)
{
    if (!ptr) {
        return 0;
    }
    uintptr_t addr = (uintptr_t)ptr;
    uintptr_t base = addr & ~(uintptr_t)(PAGE_SIZE - 1);
    size_t offset = addr - base;
    struct pmm_page_info info;
    uint64_t flags = arch_intr_save();
    int ret = -1;

    if (offset < DATA_OFFSET || pmm_page_query(base, &info) != 0 ||
        info.kind != PMM_PAGE_HEAP || info.refs != 1) {
        goto done;
    }
    struct heap_page *p = (struct heap_page *)base;
    if (p->shift == 0) {
        if (offset != DATA_OFFSET || !guard_valid(ptr, p->large_size)) {
            goto done;
        }
        pmm_free_pages(base, p->pages);
    } else {
        size_t delta = offset - DATA_OFFSET;
        unsigned i = (unsigned)(delta >> p->shift);
        if (((size_t)i << p->shift) != delta || i >= p->slots ||
            p->sizes[i] == 0 || !guard_valid(ptr, p->sizes[i])) {
            goto done;
        }
        p->sizes[i] = 0;
        int was_full = p->used == p->slots;
        if (--p->used == 0) {
            if (!was_full) {
                unlink_page(p);
            }
            pmm_free_page(base);
        } else if (was_full) {
            link_page(p);
        }
    }
    ret = 0;
done:
    arch_intr_restore(flags);
    return ret;
}

#ifdef MONO_VERIFY
void heap_selftest(void)
{
    uint64_t before = pmm_free_page_count();
    void *objects[140];
    for (unsigned i = 0; i < 140; ++i) {
        objects[i] = kmalloc(19);
        KASSERT(objects[i] && ((uintptr_t)objects[i] & (ALIGNMENT - 1)) == 0);
        memset(objects[i], (int)i, 19);
    }
    uint8_t *big = kcalloc(3, PAGE_SIZE);
    KASSERT(big && ((uintptr_t)big & (ALIGNMENT - 1)) == 0);
    for (unsigned i = 0; i < 3 * PAGE_SIZE; ++i) {
        KASSERT(big[i] == 0);
    }
    big[3 * PAGE_SIZE] ^= 1;
    KASSERT(kfree(big) != 0);
    big[3 * PAGE_SIZE] ^= 1;
    KASSERT(kfree(big + 16) != 0 && kfree(big) == 0 && kfree(big) != 0);
    for (unsigned i = 0; i < 140; ++i) {
        KASSERT(((uint8_t *)objects[i])[18] == i);
        KASSERT(kfree(objects[i]) == 0);
        KASSERT(kfree(objects[i]) != 0);
    }
    KASSERT(kcalloc(SIZE_MAX, 8) == 0 && kmalloc(SIZE_MAX) == 0);
    pmm_test_begin(0);
    KASSERT(kmalloc(19) == 0);
    pmm_test_end();
    KASSERT(pmm_free_page_count() == before);
    kprintf("[verify] heap slab and large allocation lifecycle ok\n");
}
#endif
