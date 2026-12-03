#include "tests/boot_selftest.h"
#if defined(MONO_FPGA_DMA_MOCK) || defined(MONO_FPGA_DMA_ZYNQ)
#include "drivers/fpga/axi_dma.h"
#endif

#include "console.h"
#ifdef MONO_FPGA_MOCK
#include "drivers/fpga/axi_gpio.h"
#endif
#ifndef PLATFORM_ZYNQ
#include "block/virtio_blk.h"
#endif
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
#include "sync/wait.h"
#include "tests/prodcons.h"
#include "tests/sched_demo.h"
#include "trace/trace.h"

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
#if !defined(MONO_ROOT_VIRTIO) && !defined(MONO_ROOT_SD)
    bio_selftest();
#ifndef PLATFORM_ZYNQ
    virtio_blk_selftest();
#endif
#endif
    fs_selftest();
    dev_selftest();
#ifdef MONO_FPGA_DMA_MOCK
    fpga_dma_selftest();
#endif
#ifdef MONO_FPGA_MOCK
    fpga_gpio_selftest();
#endif
    disk_sched_selftest();
    proc_pid_selftest();
    sched_policy_selftest();
    user_lifecycle_selftest();
    proc_dump();
}

static struct mutex test_mutex;
static struct condvar test_cv;
static struct completion test_done;
static struct rwlock test_rw;
static unsigned test_phase, test_value;

static void sync_worker(void)
{
    for (unsigned i = 1; i <= 32; ++i) {
        mutex_lock(&test_mutex);
        while (test_phase != 2 * i - 1) {
            cond_wait(&test_cv, &test_mutex);
        }
        test_phase = 2 * i;
        cond_signal(&test_cv);
        mutex_unlock(&test_mutex);
    }
    rwlock_read_lock(&test_rw);
    KASSERT(test_value == 73);
    rwlock_read_unlock(&test_rw);
    completion_finish(&test_done);
}

static void wait_selftest(void)
{
    struct spinlock lock = {0};
    uint64_t flags = spin_lock_irqsave(&lock);
    KASSERT(current->preempt_depth == 1 && lock.owner == current);
    spin_unlock_irqrestore(&lock, flags);
    KASSERT(!current->preempt_depth);
    mutex_init(&test_mutex);
    cond_init(&test_cv);
    completion_init(&test_done);
    rwlock_init(&test_rw);
    rwlock_write_lock(&test_rw);
    KASSERT(thread_create("sync-check", sync_worker));
    mutex_lock(&test_mutex);
    for (unsigned i = 1; i <= 32; ++i) {
        test_phase = 2 * i - 1;
        cond_signal(&test_cv);
        while (test_phase != 2 * i) {
            cond_wait(&test_cv, &test_mutex);
        }
    }
    mutex_unlock(&test_mutex);
    test_value = 73;
    rwlock_write_unlock(&test_rw);
    completion_wait(&test_done);
    KASSERT(!test_cv.queue.head && !test_done.changed.queue.head);
    kprintf("[verify] mutex condition completion rwlock ok rounds=32\n");
}

void boot_selftest_after_irq(void)
{
    wait_selftest();
#ifdef MONO_TRACE
    trace_block_bench();
#endif
    user_hello_init();
    user_fork_init();
    user_fault_init();
    sched_demo_start();
    banker_selftest();
    prodcons_selftest();
    sem_fifo_selftest();
}
