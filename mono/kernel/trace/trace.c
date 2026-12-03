#include "trace/trace.h"

#include "arch.h"
#include "console.h"
#include "fs/bio.h"
#include "lib/kprintf.h"
#include "memory/memory.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "lib/string.h"
#if defined(MONO_VERIFY) && !defined(PLATFORM_ZYNQ)
#include "block/virtio_blk.h"
#endif

#define RING_SIZE 128u

struct event { uint64_t start, elapsed, value; unsigned kind, pid; };
struct counters { uint64_t count, total, longest, value; };
static struct event ring[RING_SIZE];
static struct counters total[TRACE_NKINDS];
static uint64_t written;

static const char *const labels[] = {
    "syscall", "sched_pick_vm", "irq_service", "timer_lag", "pmm_alloc", "vm_map",
    "tlb_flush", "fork", "fault", "swap_in", "swap_out", "disk_read", "disk_write", "disk_flush",
};
_Static_assert(sizeof(labels) / sizeof(labels[0]) == TRACE_NKINDS, "trace labels");

uint64_t trace_now(void) { return arch_measure_ticks(); }

static void record(enum trace_kind kind, uint64_t start, uint64_t elapsed, uint64_t value)
{
    uint64_t flags = arch_intr_save();
    total[kind].count++;
    total[kind].total += elapsed;
    total[kind].value += value;
    if (elapsed > total[kind].longest) total[kind].longest = elapsed;
    ring[written++ % RING_SIZE] = (struct event){start, elapsed, value, kind,
                                                 current ? (unsigned)current->pid : 0};
    arch_intr_restore(flags);
}

void trace_end(enum trace_kind kind, uint64_t start, uint64_t value)
{
    record(kind, start, trace_now() - start, value);
}

void trace_sample(enum trace_kind kind, uint64_t sample)
{
    record(kind, trace_now(), sample, 0);
}

static void field(const char *name, uint64_t value)
{
    console_write(name);
    console_write_dec(value);
}

void trace_report(int dump)
{
    struct counters snapshot[TRACE_NKINDS];
    struct event tail[8];
    uint64_t flags = arch_intr_save();
    uint64_t count = written;
    unsigned n = count < 8 ? (unsigned)count : 8;
    for (unsigned i = 0; i < TRACE_NKINDS; ++i) snapshot[i] = total[i];
    for (unsigned i = 0; i < n; ++i) tail[i] = ring[(count - n + i) % RING_SIZE];
    arch_intr_restore(flags);

    field("trace: nominal_counter_hz=", arch_measure_hz());
    field(" events=", count);
    field(" overwritten=", count > RING_SIZE ? count - RING_SIZE : 0);
    console_write("\n");
    for (unsigned i = 0; i < TRACE_NKINDS; ++i) {
        console_write("trace: "); console_write(labels[i]);
        field(" count=", snapshot[i].count);
        field(" total_ticks=", snapshot[i].total);
        field(" max_ticks=", snapshot[i].longest);
        field(" value_sum=", snapshot[i].value);
        console_write("\n");
    }
    uint64_t free, contiguous;
    pmm_snapshot(&free, &contiguous);
    field("trace: free_pages=", free);
    field(" largest_free_run_pages=", contiguous);
    field(" cache_hits=", bio_hits());
    field(" cache_misses=", bio_misses());
    field(" cache_writes=", bio_writes());
    field(" max_ready_wait_ticks=", current->max_ready_wait);
    field(" current_page_table_pages=", vm_table_pages(current->pagetable));
    console_write("\n");
    if (dump) {
        for (unsigned i = 0; i < n; ++i) {
            console_write("trace: event "); console_write(labels[tail[i].kind]);
            field(" pid=", tail[i].pid);
            field(" start=", tail[i].start);
            field(" elapsed=", tail[i].elapsed);
            field(" value=", tail[i].value);
            console_write("\n");
        }
    }
    console_write("trace: summary complete\n");
}

#ifdef MONO_VERIFY
void trace_block_bench(void)
{
    static uint8_t page[BLOCK_SIZE];
    struct block_device *disk = block_find("virtio0");
    if (!disk) disk = ramdisk_bench_device();
    KASSERT(disk && disk->blocks >= 16);
    uint64_t start = trace_now();
    for (unsigned i = 0; i < 16; ++i) KASSERT(block_read(disk, i, page) == 0);
    uint64_t sequential = trace_now() - start;
    start = trace_now();
    for (unsigned i = 0; i < 16; ++i) KASSERT(block_read(disk, (i * 11) % 16, page) == 0);
    uint64_t random = trace_now() - start;
    console_write("[verify] block benchmark device=");
    console_write(disk->name);
    field(" bytes_per_pass=", 16u * BLOCK_SIZE);
    field(" seq_read_ticks=", sequential);
    field(" random_read_ticks=", random);
    int scratch = strcmp(disk->name, "ram-bench") == 0;
#if defined(MONO_VERIFY) && !defined(PLATFORM_ZYNQ)
    scratch |= strcmp(disk->name, "virtio0") == 0 && virtio_blk_fixture_ok();
#endif
    if (scratch && disk->blocks >= 32) {
        uint64_t from = disk->blocks - 17; /* keep the last-block fixture marker */
        start = trace_now();
        for (unsigned i = 0; i < 16; ++i) KASSERT(block_write(disk, from + i, page) == 0);
        uint64_t seq_write = trace_now() - start;
        start = trace_now();
        for (unsigned i = 0; i < 16; ++i) KASSERT(block_write(disk, from + (i * 11) % 16, page) == 0);
        field(" seq_write_ticks=", seq_write);
        field(" random_write_ticks=", trace_now() - start);
    }
    console_write("\n");
}

#endif
