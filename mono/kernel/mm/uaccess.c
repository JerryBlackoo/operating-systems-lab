#include "mm/uaccess.h"

#include "arch.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "mm/trap_vm.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"

int user_range_valid(uint64_t va, uint64_t len)
{
    return len == 0 || (va >= USER_BASE && va < USER_STACK_TOP &&
                        len <= USER_STACK_TOP - va);
}

static int resolve(uint64_t pt, uint64_t va, unsigned access, uint64_t *pa)
{
    unsigned perm;
    if (pt == 0) {
        return -1;
    }
    int mapped = vm_lookup(pt, va, pa, &perm);
    int write = (access & VM_WRITE) != 0;
    if (!mapped || (write && (perm & (VM_USER | VM_READ | VM_WRITE)) == (VM_USER | VM_READ))) {
        /* Only the owning process and VMA may materialize a missing page or
         * resolve a logically writable COW mapping. Never bypass a ro VMA. */
        if (!current || !current->mm || pt != current->pagetable ||
            !vm_handle_fault(va, write, (access & VM_EXEC) != 0) ||
            !vm_lookup(pt, va, pa, &perm)) {
            return -1;
        }
    }
    access |= VM_USER;
    if ((perm & access) != access) {
        return -1;
    }
    (void)vm_set_young(pt, va, 1);
    return 0;
}

static uint64_t page_span(uint64_t va, uint64_t len)
{
    uint64_t left = PAGE_SIZE - (va & (PAGE_SIZE - 1));
    return len < left ? len : left;
}

int vm_check_access(uint64_t pt, uint64_t va, uint64_t len, unsigned access)
{
    if ((access & ~(VM_READ | VM_WRITE | VM_EXEC)) != 0 ||
        !user_range_valid(va, len)) {
        return -1;
    }
    for (uint64_t done = 0; done < len; done += page_span(va + done, len - done)) {
        uint64_t pa;
        if (resolve(pt, va + done, access, &pa) != 0) {
            return -1;
        }
    }
    return 0;
}

static int copy_user(uint64_t pt, void *dst, const void *src,
                     uint64_t va, uint64_t len)
{
    unsigned access = dst ? VM_READ : VM_WRITE;

    if (!user_range_valid(va, len)) {
        return -1;
    }
    /* Preflight short syscall buffers before touching bytes. No persistent
     * physical address is kept: a subsequent page fault may evict an earlier page. */
    if (vm_check_access(pt, va, len, access) != 0) {
        return -1;
    }
    for (uint64_t done = 0; done < len;) {
        uint64_t pa;
        uint64_t n = page_span(va + done, len - done);
        uint64_t flags = arch_intr_save();
        if (resolve(pt, va + done, access, &pa) != 0) {
            arch_intr_restore(flags);
            return -1;
        }
        if (dst) {
            memcpy((uint8_t *)dst + done, (const void *)(uintptr_t)pa, n);
        } else {
            memcpy((void *)(uintptr_t)pa, (const uint8_t *)src + done, n);
        }
        arch_intr_restore(flags);
        done += n;
    }
    return 0;
}

int copy_from_user(uint64_t pt, void *dst, uint64_t src, uint64_t len)
{
    return copy_user(pt, dst, 0, src, len);
}

int copy_to_user(uint64_t pt, uint64_t dst, const void *src, uint64_t len)
{
    return copy_user(pt, 0, src, dst, len);
}

int copy_string_from_user(uint64_t pt, char *dst, uint64_t src, uint64_t max)
{
    uint64_t done = 0;
    while (done < max && user_range_valid(src, 1)) {
        uint64_t pa;
        uint64_t n = page_span(src, max - done);
        uint64_t flags = arch_intr_save();
        if (resolve(pt, src, VM_READ, &pa) != 0) {
            arch_intr_restore(flags);
            break;
        }
        const char *bytes = (const char *)(uintptr_t)pa;
        for (uint64_t i = 0; i < n; ++i) {
            if ((dst[done++] = bytes[i]) == '\0') {
                arch_intr_restore(flags);
                return 0;
            }
        }
        arch_intr_restore(flags);
        src += n;
    }
    if (max != 0) {
        dst[0] = '\0';
    }
    return -1;
}
