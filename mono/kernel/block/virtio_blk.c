#include "block/virtio_blk.h"

#include "arch/riscv/csr.h"
#include "arch.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#define MMIO_FIRST 0x10001000u
#define MMIO_LAST  0x10008000u
#define MMIO_STEP  0x1000u
#define VQ_N 8u
#define BLOCK_SECTORS (BLOCK_SIZE / 512u)

enum {
    MAGIC = 0x00, VERSION = 0x04, DEVICE_ID = 0x08,
    DEVICE_FEATURES = 0x10, DEVICE_FEATURES_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_FEATURES_SEL = 0x24,
    QUEUE_SEL = 0x30, QUEUE_MAX = 0x34, QUEUE_NUM = 0x38, QUEUE_READY = 0x44,
    QUEUE_NOTIFY = 0x50, INTERRUPT_STATUS = 0x60, INTERRUPT_ACK = 0x64,
    STATUS = 0x70, QUEUE_DESC = 0x80, QUEUE_DRIVER = 0x90, QUEUE_DEVICE = 0xa0,
    GENERATION = 0xfc, CONFIG = 0x100,
};
enum { ACK = 1, DRIVER = 2, DRIVER_OK = 4, FEATURES_OK = 8, FAILED = 128 };
enum { DESC_NEXT = 1, DESC_WRITE = 2, FEATURE_FLUSH = 9, FEATURE_RO = 5 };

struct descriptor { uint64_t addr; uint32_t len; uint16_t flags, next; };
struct avail_ring { uint16_t flags, idx, ring[VQ_N]; };
struct used_entry { uint32_t id, len; };
struct used_ring { uint16_t flags, idx; struct used_entry ring[VQ_N]; };
struct blk_header { uint32_t type, reserved; uint64_t sector; };

static struct descriptor desc[VQ_N] __attribute__((aligned(16)));
static struct avail_ring avail __attribute__((aligned(2)));
static volatile struct used_ring used __attribute__((aligned(4)));
static struct blk_header header;
static uint8_t bounce[BLOCK_SIZE] __attribute__((aligned(16)));
static volatile uint8_t reply;
static uint16_t last_used;
static uintptr_t mmio;
static int have_flush, read_only, dead;

static uint32_t reg(uint32_t off)
{
    return mmio_read32(mmio + off);
}

static void put(uint32_t off, uint32_t value)
{
    mmio_write32(mmio + off, value);
}

static void put_address(uint32_t off, const volatile void *ptr)
{
    uint64_t addr = (uintptr_t)ptr; /* QEMU virt RAM identity-mapped, DMA uses PA */
    put(off, (uint32_t)addr);
    put(off + 4, (uint32_t)(addr >> 32));
}

static int fail(int err)
{
    dead = 1;
    put(STATUS, reg(STATUS) | FAILED);
    return err;
}

static int single_request(enum block_op op, uint64_t block, void *data)
{
    if (dead) {
        return BLOCK_EIO;
    }
    if ((op == BLOCK_FLUSH && !have_flush) || (op == BLOCK_WRITE && read_only)) {
        return BLOCK_ENOTSUP;
    }
    const int flush = op == BLOCK_FLUSH;
    unsigned end = flush ? 1 : 2;
    header = (struct blk_header){flush ? 4u : op == BLOCK_WRITE ? 1u : 0u, 0,
                                 flush ? 0 : block * BLOCK_SECTORS};
    if (op == BLOCK_WRITE) {
        memcpy(bounce, data, BLOCK_SIZE);
    }
    reply = 0xff;
    desc[0] = (struct descriptor){(uintptr_t)&header, sizeof(header), DESC_NEXT, 1};
    if (!flush) {
        desc[1] = (struct descriptor){(uintptr_t)bounce, BLOCK_SIZE,
                        (uint16_t)(DESC_NEXT | (op == BLOCK_READ ? DESC_WRITE : 0)), 2};
    }
    desc[end] = (struct descriptor){(uintptr_t)&reply, 1, DESC_WRITE, 0};

    uint16_t ix = avail.idx;
    avail.ring[ix % VQ_N] = 0;
    __asm__ volatile("fence rw, rw" ::: "memory");
    *(volatile uint16_t *)&avail.idx = (uint16_t)(ix + 1);
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    put(QUEUE_NOTIFY, 0);

    uint64_t start = csr_read(time);
    while (used.idx == last_used) {
        if (csr_read(time) - start > 50000000ULL) { /* QEMU virt 10 MHz: 5s */
            return fail(BLOCK_ETIMEOUT);
        }
    }
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    uint32_t id = used.ring[last_used % VQ_N].id;
    uint32_t len = used.ring[last_used++ % VQ_N].len;
    put(INTERRUPT_ACK, reg(INTERRUPT_STATUS) & 3u);
    if (id != 0 || len < 1) {
        return fail(BLOCK_EIO);
    }
    if (reply == 2) {
        return BLOCK_ENOTSUP;
    }
    if (reply != 0 || len != (op == BLOCK_READ ? BLOCK_SIZE + 1 : 1)) {
        return BLOCK_EIO;
    }
    if (op == BLOCK_READ) {
        memcpy(data, bounce, BLOCK_SIZE);
    }
    return BLOCK_OK;
}

static int execute(struct block_device *dev, struct bio_request *r)
{
    (void)dev;
    if (r->op == BLOCK_FLUSH) {
        return single_request(r->op, 0, 0);
    }
    for (uint32_t i = 0; i < r->count; ++i) {
        int ret = single_request(r->op, r->block + i, (uint8_t *)r->data + i * BLOCK_SIZE);
        if (ret != BLOCK_OK) {
            return ret;
        }
    }
    return BLOCK_OK;
}

struct block_device *virtio_blk_init(void)
{
    static struct block_device dev = {.name = "virtio0", .execute = execute};
    struct block_device *registered = block_find(dev.name);
    if (registered) {
        return registered;
    }
    uintptr_t found = 0;
    for (mmio = MMIO_FIRST; mmio <= MMIO_LAST; mmio += MMIO_STEP) {
        if (reg(MAGIC) == 0x74726976u && reg(VERSION) == 2 && reg(DEVICE_ID) == 2) {
            if (found) {
                return 0; /* Until multi-device queues are implemented, no ambiguity. */
            }
            found = mmio;
        }
    }
    if (!found) {
        return 0;
    }
    mmio = found;
    put(STATUS, 0);
    if (reg(STATUS)) {
        return 0;
    }
    put(STATUS, ACK | DRIVER);
    put(DEVICE_FEATURES_SEL, 1);
    if (!(reg(DEVICE_FEATURES) & 1)) {
        fail(BLOCK_ENOTSUP);
        return 0;
    }
    put(DEVICE_FEATURES_SEL, 0);
    uint32_t features = reg(DEVICE_FEATURES);
    read_only = !!(features & (1u << FEATURE_RO));
    have_flush = !!(features & (1u << FEATURE_FLUSH));
    put(DRIVER_FEATURES_SEL, 0);
    put(DRIVER_FEATURES, features & ((1u << FEATURE_RO) | (1u << FEATURE_FLUSH)));
    put(DRIVER_FEATURES_SEL, 1);
    put(DRIVER_FEATURES, 1); /* VIRTIO_F_VERSION_1 */
    put(STATUS, ACK | DRIVER | FEATURES_OK);
    if (!(reg(STATUS) & FEATURES_OK)) {
        fail(BLOCK_ENOTSUP);
        return 0;
    }
    put(QUEUE_SEL, 0);
    if (reg(QUEUE_READY) || reg(QUEUE_MAX) < VQ_N) {
        fail(BLOCK_EIO);
        return 0;
    }
    last_used = 0;
    dead = 0;
    memset(desc, 0, sizeof(desc));
    memset(&avail, 0, sizeof(avail));
    memset((void *)&used, 0, sizeof(used));
    avail.flags = 1; /* polled completions: suppress device notifications */
    put(QUEUE_NUM, VQ_N);
    put_address(QUEUE_DESC, desc);
    put_address(QUEUE_DRIVER, &avail);
    put_address(QUEUE_DEVICE, &used);
    put(QUEUE_READY, 1);
    put(STATUS, ACK | DRIVER | FEATURES_OK | DRIVER_OK);
    for (unsigned n = 0; n < 8; ++n) {
        uint32_t gen = reg(GENERATION);
        uint64_t low = reg(CONFIG);
        uint64_t high = reg(CONFIG + 4);
        if (gen == reg(GENERATION)) {
            dev.blocks = ((high << 32) | low) / BLOCK_SECTORS;
            return block_register(&dev) == BLOCK_OK ? &dev : 0;
        }
    }
    fail(BLOCK_EIO);
    return 0;
}

#ifdef MONO_VERIFY
static int fixture_ready;

int virtio_blk_fixture_ok(void) { return fixture_ready; }

void virtio_blk_selftest(void)
{
    static uint8_t sent[BLOCK_SIZE], got[BLOCK_SIZE];
    struct block_device *dev = virtio_blk_init();
    KASSERT(dev && block_capacity(dev) >= 2);
    uint64_t last = block_capacity(dev) - 1;
    static const char fixture[] = "MONO-QEMU-SCRATCH-v1";
    KASSERT(block_read(dev, last, got) == BLOCK_OK &&
            memcmp(got, fixture, sizeof(fixture) - 1) == 0);
    fixture_ready = 1;
    for (unsigned i = 0; i < BLOCK_SIZE; ++i) {
        sent[i] = (uint8_t)(i * 17u + 91u);
    }
    KASSERT(block_write(dev, last - 1, sent) == BLOCK_OK);
    KASSERT(block_flush(dev) == BLOCK_OK);
    KASSERT(block_read(dev, last - 1, got) == BLOCK_OK && memcmp(sent, got, BLOCK_SIZE) == 0);
    KASSERT(block_read(dev, last + 1, got) == BLOCK_EINVAL);
    kprintf("[verify] VirtIO modern MMIO read write flush and bounds ok\n");
}
#endif
