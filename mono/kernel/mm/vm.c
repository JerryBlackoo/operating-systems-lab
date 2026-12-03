#include "mm/vm.h"

#include "arch/arch_vm.h"
#include "console.h"
#include "lib/kprintf.h"
#include "memory/memory.h"
#include "mm/uaccess.h"
#include "proc/user.h"
#include "trace/trace.h"

void vm_init(void)
{
    arch_vm_init();
}

uint64_t vm_kernel_pagetable(void)
{
    return arch_vm_kernel_pagetable();
}

uint64_t vm_new(void)
{
    return arch_vm_new();
}

int vm_map(uint64_t pagetable, uint64_t va, uint64_t pa, int perm)
{
    uint64_t start = trace_now();
    int rc = arch_vm_map(pagetable, va, pa, perm);
    trace_end(TRACE_MAP, start, rc == 0);
    return rc;
}

int vm_replace_page(uint64_t pt, uint64_t va, uint64_t expected, uint64_t pa, unsigned perm)
{
    if (!pt || ((va | expected | pa) & (PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    return arch_vm_replace_page(pt, va, expected, pa, perm);
}

int vm_set_young(uint64_t pt, uint64_t va, int young)
{
    return pt ? arch_vm_set_young(pt, va, young) : -1;
}

void vm_unmap(uint64_t pagetable, uint64_t va)
{
    arch_vm_unmap(pagetable, va);
}

int vm_lookup(uint64_t pagetable, uint64_t va, uint64_t *pa, unsigned *perm)
{
    return arch_vm_lookup(pagetable, va, pa, perm);
}

uint64_t vm_translate(uint64_t pagetable, uint64_t va)
{
    uint64_t pa;
    unsigned perm;
    return vm_lookup(pagetable, va, &pa, &perm) ? pa : 0;
}

void vm_switch(uint64_t pagetable)
{
    arch_vm_switch(pagetable);
}

void vm_free(uint64_t pagetable)
{
    arch_vm_free(pagetable);
}

unsigned vm_table_pages(uint64_t pt) { return arch_vm_table_pages(pt); }

int vm_enabled(void)
{
    return arch_vm_enabled();
}

/* 在 pt 上完成映射自测；调用前 pt 必须已生效，测试 VA 才能被访问。 */
static void vm_selftest_on(uint64_t pt)
{
    const uint64_t va = 0x50000000UL;
    const uint64_t ro_va = 0x50001000UL;
    volatile uint64_t *p;
    uint64_t page;
    uint64_t ro_page;

    page = pmm_alloc_page();
    if (page == 0) {
        kprintf("[vm] selftest: no free page\n");
        return;
    }
    if (vm_map(pt, va, page, VM_READ | VM_WRITE) != 0) {
        kprintf("[vm] selftest: map failed\n");
        pmm_free_page(page);
        return;
    }
    p = (volatile uint64_t *)va;
    *p = 0x12345678UL;
    if (*p != 0x12345678UL) {
        kprintf("[vm] selftest: readback mismatch\n");
    } else {
#ifdef PLATFORM_ZYNQ
        kprintf("[vm] selftest map/unmap ok (ARM 4KiB)\n");
#else
        kprintf("[vm] selftest map/unmap ok\n");
#endif
    }
    vm_unmap(pt, va);
    pmm_free_page(page);

    /* 只读映射自测：内核只读页可读；ARM 侧同时覆盖 AP[1:0]=01 + AP[2]=1
     * 的特权只读编码，避免再次落入 0b100 保留编码。 */
    ro_page = pmm_alloc_page();
    if (ro_page == 0) {
        kprintf("[vm] read-only selftest: no free page\n");
        return;
    }
    if (vm_map(pt, ro_va, ro_page, VM_READ) != 0) {
        kprintf("[vm] read-only selftest: map failed\n");
        pmm_free_page(ro_page);
        return;
    }
    p = (volatile uint64_t *)ro_va;
    (void)*p;
    vm_unmap(pt, ro_va);
    pmm_free_page(ro_page);
    kprintf("[vm] read-only map ok\n");
}

#ifdef MONO_VERIFY
static void vm_access_selftest(uint64_t pt)
{
    const uint64_t va = USER_BASE;
    uint64_t rw = pmm_alloc_page();
    uint64_t ro = pmm_alloc_page();
    uint64_t priv = pmm_alloc_page();
    char buf[4] = {0};
    char *rw_page = (char *)(uintptr_t)rw;
    char *ro_page = (char *)(uintptr_t)ro;
    KASSERT(rw && ro && priv);
    KASSERT(vm_map(pt, va, rw, VM_USER | VM_READ | VM_WRITE) == 0);
    KASSERT(vm_map(pt, va + PAGE_SIZE, ro, VM_USER | VM_READ) == 0);
    KASSERT(vm_map(pt, va + 2 * PAGE_SIZE, priv, VM_READ | VM_WRITE) == 0);

    rw_page[PAGE_SIZE - 1] = 'a';
    ro_page[0] = 'b';
    ro_page[1] = '\0';
    KASSERT(copy_from_user(pt, buf, va + PAGE_SIZE - 1, 2) == 0 &&
            buf[0] == 'a' && buf[1] == 'b');
    KASSERT(copy_string_from_user(pt, buf, va + PAGE_SIZE - 1, sizeof(buf)) == 0 &&
            buf[0] == 'a' && buf[1] == 'b' && buf[2] == '\0');
    KASSERT(copy_to_user(pt, va + PAGE_SIZE - 1, "xy", 2) != 0 &&
            rw_page[PAGE_SIZE - 1] == 'a' && ro_page[0] == 'b');
    KASSERT(copy_from_user(pt, buf, va + 2 * PAGE_SIZE, 1) != 0);
    KASSERT(copy_to_user(pt, va + 2 * PAGE_SIZE, "x", 1) != 0);
    KASSERT(copy_from_user(pt, buf, va + 3 * PAGE_SIZE, 1) != 0);
    KASSERT(copy_from_user(pt, buf, UINT64_MAX, 2) != 0);
    KASSERT(copy_to_user(pt, USER_STACK_TOP - 1, "xy", 2) != 0);
    KASSERT(copy_string_from_user(pt, buf, va + PAGE_SIZE - 1, 2) != 0);
    KASSERT(copy_string_from_user(pt, buf, va, 0) != 0);
    KASSERT(copy_to_user(pt, UINT64_MAX, "", 0) == 0);

    for (unsigned i = 0; i < 3; ++i) {
        vm_unmap(pt, va + i * PAGE_SIZE);
    }
    pmm_free_page(rw);
    pmm_free_page(ro);
    pmm_free_page(priv);
    kprintf("[verify] user copy permissions and cross-page isolation ok\n");
}
#endif

void vm_selftest(void)
{
    uint64_t free_before = pmm_free_page_count();
    /* 用临时页表自测：测试结束后 vm_free 会把 walk()/l2_for() 为
     * 0x50000000 新建的中间页表一并回收，不在内核页表里留下空表。 */
    uint64_t pt = vm_new();

    if (pt == 0) {
        kprintf("[vm] selftest: no free page table\n");
        return;
    }
#ifdef MONO_VERIFY
    uint64_t first = pmm_alloc_page();
    uint64_t second = pmm_alloc_page();
    const uint64_t test_va = 0x51000000UL;
    if (first == 0 || second == 0) {
        panic("[verify] no pages for VM fixture");
    }
    uint64_t before_map = pmm_free_page_count();
#ifdef PLATFORM_ZYNQ
    pmm_test_begin(0); /* first ARM small-page mapping needs an L2 table */
#else
    pmm_test_begin(1); /* let Sv39 build one intermediate node, then fail */
#endif
    int failed_map = vm_map(pt, test_va, first, VM_READ | VM_WRITE);
    pmm_test_end();
    if (failed_map == 0 || pmm_free_page_count() != before_map ||
        vm_translate(pt, test_va) != 0) {
        panic("[verify] page-table rollback");
    }
    if (vm_map(pt, test_va, first, VM_READ | VM_WRITE) != 0 ||
        vm_map(pt, test_va, second, VM_READ | VM_WRITE) == 0 ||
        vm_translate(pt, test_va) != first) {
        panic("[verify] mapping ownership changed");
    }
    vm_unmap(pt, test_va);
    pmm_free_page(first);
    pmm_free_page(second);
    kprintf("[verify] mapping ownership and rollback ok\n");
    vm_access_selftest(pt);
#endif
    vm_switch(pt);
    vm_selftest_on(pt);
    vm_switch(vm_kernel_pagetable());
    vm_free(pt);

    if (pmm_free_page_count() != free_before) {
        kprintf("[vm] selftest: page accounting mismatch\n");
    }
}
