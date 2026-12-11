#include <stddef.h>
#include "vm.h"

static bool valid_range(uint32_t as, uint64_t lo, uint64_t len)
{
    return as && len && !((lo | len) & (VM_PAGE - 1)) &&
           lo < VM_LIMIT && len <= VM_LIMIT - lo;
}

static const struct vm_region *find_region(const struct vm *vm, uint32_t as, uint64_t va)
{
    for (unsigned i = 0; i < VM_REGIONS; i++) {
        const struct vm_region *region = &vm->regions[i];
        if (region->as == as && region->lo <= va && va < region->hi)
            return region;
    }
    return NULL;
}

enum vm_result vm_reserve(struct vm *vm, uint32_t as, uint64_t lo, uint64_t len, unsigned rights)
{
    if (!valid_range(as, lo, len))
        return VM_BAD_RANGE;
    if (!rights || (rights & ~(ABI_READ | ABI_WRITE | ABI_EXEC)) ||
        ((rights & ABI_WRITE) && !(rights & ABI_READ)) ||
        ((rights & ABI_WRITE) && (rights & ABI_EXEC)))
        return VM_DENIED; /* 与 loader 一致：不生成 W+X 页 */


    const uint64_t hi = lo + len;
    struct vm_region *free_region = NULL;
    for (unsigned i = 0; i < VM_REGIONS; i++) {
        struct vm_region *region = &vm->regions[i];
        if (region->as == as && region->lo < hi && lo < region->hi)
            return VM_CONFLICT;
        if (!region->as && !free_region)
            free_region = region;
    }
    if (!free_region)
        return VM_NO_SPACE;

    *free_region = (struct vm_region){.as = as, .lo = lo, .hi = hi, .rights = rights};
    return VM_OK;
}

enum vm_result vm_fault(struct vm *vm, uint32_t as, uint64_t va, unsigned access)
{
    if (!as || (access != ABI_READ && access != ABI_WRITE && access != ABI_EXEC))
        return VM_DENIED;

    const struct vm_region *region = find_region(vm, as, va);
    if (!region || !(region->rights & access))
        return VM_DENIED;

    const uint64_t page_va = va & ~(uint64_t)(VM_PAGE - 1);
    struct vm_page *free_page = NULL;
    for (unsigned i = 0; i < VM_PAGES; i++) {
        struct vm_page *page = &vm->pages[i];
        if (page->as == as && page->va == page_va)
            return VM_RESUME; /* 已驻留：权限已在上方检查 */
        if (!page->as && !free_page)
            free_page = page;
    }
    if (!free_page)
        return VM_NO_SPACE;

    const struct vm_port *port = vm->port;
    const uint32_t frame = port->alloc(port->ctx);
    if (!frame)
        return VM_NO_SPACE;

    port->clear(port->ctx, frame);
    const bool mapped = port->map(port->ctx, as, page_va, frame, region->rights);
    /*
     * map 成功时页表持有自己的引用；这里统一释放分配时的临时引用。
     * map 失败时这是最后一枚引用，帧会被回收。
     */
    port->unref(port->ctx, frame);
    if (!mapped)
        return VM_MAP_ERROR;

    *free_page = (struct vm_page){.as = as, .va = page_va, .frame = frame};
    return VM_RESUME;
}

enum vm_result vm_release(struct vm *vm, uint32_t as, uint64_t lo, uint64_t len)
{
    if (!valid_range(as, lo, len))
        return VM_BAD_RANGE;

    const uint64_t hi = lo + len;
    for (unsigned i = 0; i < VM_REGIONS; i++) {
        struct vm_region *region = &vm->regions[i];
        if (region->as != as || region->lo != lo || region->hi != hi)
            continue;

        /*
         * 先逐页撤销映射，**全部成功**才删记录。
         *
         * 旧实现忽略 unmap 的返回值：若某一页解除失败（例如权限不足或
         * 该页已不在页表里），驻留页记录照样被清掉、区间照样归还，函数
         * 还回 VM_OK。结果是物理页仍映射着，而 VM 再也不记得它需要清理，
         * 进程退出时也不会再有人回收。
         *
         * 这里改为：任一页失败就保留全部记录并返回 VM_MAP_ERROR，让调用者
         * 看到真实结果；已成功撤销的页保持已撤销状态（重复 unmap 幂等），
         * 下次重试会跳过它们。
         */
        for (unsigned j = 0; j < VM_PAGES; j++) {
            struct vm_page *page = &vm->pages[j];
            if (page->as == as && lo <= page->va && page->va < hi) {
                if (!vm->port->unmap(vm->port->ctx, as, page->va))
                    return VM_MAP_ERROR;
                *page = (struct vm_page){0};
            }
        }
        *region = (struct vm_region){0};
        return VM_OK;
    }
    return VM_BAD_RANGE;
}

unsigned vm_forget(struct vm *vm, uint32_t as)
{
    unsigned dropped = 0;

    if (vm == 0 || as == 0) {
        return 0;
    }
    /*
     * 进程已退出，这里**必须**清记录而不能因 unmap 失败提前返回：
     * AS 正在销毁，残留的 page 槽位会让 VM 在后续 400 页内耗尽 VM_PAGES。
     * 失败只可能来自「页本来就不在页表里」，此时记录确实该丢。
     * 与 vm_release() 的语义差异是刻意的：那边是进程仍在运行、需要
     * 如实上报；这里是终态清理，无条件回收。
     */
    for (unsigned i = 0; i < VM_PAGES; i++) {
        struct vm_page *page = &vm->pages[i];

        if (page->as == as) {
            (void)vm->port->unmap(vm->port->ctx, as, page->va);
            *page = (struct vm_page){0};
        }
    }
    for (unsigned i = 0; i < VM_REGIONS; i++) {
        struct vm_region *region = &vm->regions[i];

        if (region->as == as) {
            *region = (struct vm_region){0};
            dropped++;
        }
    }
    return dropped;
}
