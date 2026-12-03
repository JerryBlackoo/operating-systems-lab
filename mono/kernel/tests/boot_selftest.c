#include "tests/boot_selftest.h"

#include "console.h"
#include "dev/device.h"
#include "fs/bio.h"
#include "fs/disk_sched.h"
#include "fs/fs.h"
#include "lib/kprintf.h"
#include "memory/memory.h"
#include "memory/heap.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "proc/user.h"
#include "sync/banker.h"
#include "tests/prodcons.h"
#include "tests/sched_demo.h"

static void pmm_selftest(void)
{
    uint64_t first = pmm_alloc_page();
    uint64_t second = pmm_alloc_page();

    KASSERT(first != 0 && second != 0 && first != second);

    console_write("[mem] selftest: allocated ");
    console_write_hex(first);
    console_write(" and ");
    console_write_hex(second);
    console_write("\n");

    pmm_free_page(first);
    pmm_free_page(second);

    console_write("[mem] selftest: pages returned, ");
    console_write_dec(pmm_free_page_count());
    console_write(" free pages\n");
}

void boot_selftest_before_irq(void)
{
    pmm_selftest();
    heap_selftest();
    vm_selftest();
    bio_selftest();
    fs_selftest();
    dev_selftest();
    disk_sched_selftest();
    proc_pid_selftest();
    sched_policy_selftest();
    user_lifecycle_selftest();
    proc_dump();
}

void boot_selftest_after_irq(void)
{
    user_hello_init();
    user_fork_init();
    user_fault_init();
    sched_demo_start();
    banker_selftest();
    prodcons_selftest();
    sem_fifo_selftest();
}
