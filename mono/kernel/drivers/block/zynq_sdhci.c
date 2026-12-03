#include "drivers/block/zynq_sdhci.h"

#include "arch.h"
#include "lib/kprintf.h"
#include "lib/string.h"

#ifndef MONO_SD_ROOT_LBA
#define MONO_SD_ROOT_LBA 0u
#endif

#define BASE 0xE0100000u
#define SECTOR_SIZE 512u
#define SECTORS_PER_BLOCK (BLOCK_SIZE / SECTOR_SIZE)
#define POLL_MAX 2000000u

enum {
    BLKSIZE = 0x04, BLKCNT = 0x06, ARG = 0x08, XFER = 0x0c, COMMAND = 0x0e,
    RESPONSE = 0x10, BUFFER = 0x20, PRESENT = 0x24, HOST = 0x28, POWER = 0x29,
    CLOCK = 0x2c, TIMEOUT = 0x2e, RESET = 0x2f,
    INT_STATUS = 0x30, INT_ENABLE = 0x34, INT_SIGNAL = 0x38,
};
enum {
    CMD_DONE = 1u, XFER_DONE = 2u, CAN_WRITE = 1u << 4, CAN_READ = 1u << 5,
    ERRORS = 0xffff8000u, CARD_PRESENT = 1u << 16,
    INHIBIT_CMD = 1, INHIBIT_DATA = 2,
    R_NONE = 0, R136 = 9, R48 = 26, R48_BUSY = 27, R48_NOCRC = 2, HAS_DATA = 32,
};
#define R1_ERRORS 0xfdffe008u

static uint32_t rca;
static int high_capacity;

static uint8_t r8(unsigned off) { return mmio_read8(BASE + off); }
static uint32_t r32(unsigned off) { return mmio_read32(BASE + off); }
static void w8(unsigned off, uint8_t n) { mmio_write8(BASE + off, n); }
static void w32(unsigned off, uint32_t n) { mmio_write32(BASE + off, n); }

static uint16_t r16(unsigned off)
{
    uint16_t v = *(volatile uint16_t *)(uintptr_t)(BASE + off);
    arch_mmio_barrier();
    return v;
}

static void w16(unsigned off, uint16_t v)
{
    arch_mmio_barrier();
    *(volatile uint16_t *)(uintptr_t)(BASE + off) = v;
    arch_mmio_barrier();
}

static int wait_mask(unsigned off, uint32_t mask, int set)
{
    for (unsigned i = 0; i < POLL_MAX; ++i) {
        if (!!(r32(off) & mask) == set) return BLOCK_OK;
    }
    return BLOCK_ETIMEOUT;
}

static int reset(uint8_t bits)
{
    w8(RESET, bits);
    for (unsigned i = 0; i < POLL_MAX; ++i) {
        if (!(r8(RESET) & bits)) return BLOCK_OK;
    }
    return BLOCK_ETIMEOUT;
}

static int irq_poll(uint32_t bit)
{
    for (unsigned i = 0; i < POLL_MAX; ++i) {
        uint32_t irq = r32(INT_STATUS);
        if (irq & ERRORS) {
            w32(INT_STATUS, irq);
            return BLOCK_EIO;
        }
        if (irq & bit) {
            w32(INT_STATUS, bit);
            return BLOCK_OK;
        }
    }
    return BLOCK_ETIMEOUT;
}

static int card_clock(uint16_t divisor)
{
    w16(CLOCK, 0);
    w16(CLOCK, (uint16_t)((divisor << 8) | 1u));
    for (unsigned i = 0; i < POLL_MAX; ++i) {
        uint16_t clk = r16(CLOCK);
        if (clk & 2u) {
            w16(CLOCK, (uint16_t)(clk | 4u));
            return BLOCK_OK;
        }
    }
    return BLOCK_ETIMEOUT;
}

static int cmd(unsigned idx, unsigned mode, uint32_t arg, uint32_t *resp)
{
    uint32_t mask = INHIBIT_CMD;
    if ((mode & HAS_DATA) || mode == R48_BUSY) mask |= INHIBIT_DATA;
    if (wait_mask(PRESENT, mask, 0) != BLOCK_OK) return BLOCK_ETIMEOUT;
    w32(INT_STATUS, UINT32_MAX);
    w32(ARG, arg);
    w16(COMMAND, (uint16_t)((idx << 8) | mode));
    int rc = irq_poll(CMD_DONE);
    if (rc == BLOCK_OK && resp) *resp = r32(RESPONSE);
    return rc;
}

static int app_cmd(unsigned idx, uint32_t arg, uint32_t *resp)
{
    uint32_t status;
    int rc = cmd(55, R48, rca, &status);
    if (rc != BLOCK_OK || (status & R1_ERRORS)) return BLOCK_EIO;
    return cmd(idx, R48_NOCRC, arg, resp);
}

static uint32_t bits(const uint32_t words[4], unsigned start, unsigned count)
{
    uint32_t out = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned bit = start + i;
        out |= ((words[3 - bit / 32] >> (bit % 32)) & 1u) << i;
    }
    return out;
}

static uint64_t sector_count(void)
{
    uint32_t csd[4];
    for (unsigned i = 0; i < 4; ++i) {
        unsigned off = RESPONSE + (3 - i) * 4;
        csd[i] = r32(off) << 8;
        if (i < 3) csd[i] |= r8(off - 1);
    }
    unsigned version = bits(csd, 126, 2);
    if (version == 1) return ((uint64_t)bits(csd, 48, 22) + 1u) * 1024u;
    if (version == 0) {
        unsigned bl = bits(csd, 80, 4), mult = bits(csd, 47, 3) + 2;
        if (bl < 9 || bl > 11) return 0;
        return ((uint64_t)bits(csd, 62, 12) + 1u) << (bl + mult - 9);
    }
    return 0;
}

static int sector_io(uint64_t lba, uint8_t *data, int writing)
{
    if (lba > (high_capacity ? (uint64_t)UINT32_MAX : UINT32_MAX / SECTOR_SIZE)) {
        return BLOCK_EINVAL;
    }
    uint32_t status;
    w16(BLKSIZE, SECTOR_SIZE);
    w16(BLKCNT, 1);
    w16(XFER, writing ? 0 : (1u << 4));
    int rc = cmd(writing ? 24 : 17, R48 | HAS_DATA,
                 (uint32_t)(high_capacity ? lba : lba * SECTOR_SIZE), &status);
    if (rc != BLOCK_OK || (status & R1_ERRORS)) goto error;
    rc = irq_poll(writing ? CAN_WRITE : CAN_READ);
    if (rc != BLOCK_OK) goto error;
    for (unsigned i = 0; i < SECTOR_SIZE; i += sizeof(uint32_t)) {
        uint32_t value;
        if (writing) {
            memcpy(&value, data + i, sizeof(value));
            w32(BUFFER, value);
        } else {
            value = r32(BUFFER);
            memcpy(data + i, &value, sizeof(value));
        }
    }
    rc = irq_poll(XFER_DONE);
    if (rc == BLOCK_OK) return rc;
error:
    (void)reset(6);
    return rc == BLOCK_OK ? BLOCK_EIO : rc;
}

static int flush_card(void)
{
    for (unsigned i = 0; i < 128; ++i) {
        uint32_t status;
        int rc = cmd(13, R48, rca, &status);
        if (rc != BLOCK_OK || (status & R1_ERRORS)) return BLOCK_EIO;
        if ((status & (1u << 8)) && ((status >> 9) & 15u) == 4) return BLOCK_OK;
    }
    return BLOCK_ETIMEOUT;
}

static int execute(struct block_device *dev, struct bio_request *req)
{
    (void)dev;
    if (req->op == BLOCK_FLUSH) return flush_card();
    uint64_t sector = (uint64_t)MONO_SD_ROOT_LBA + req->block * SECTORS_PER_BLOCK;
    for (uint32_t i = 0; i < req->count * SECTORS_PER_BLOCK; ++i) {
        int rc = sector_io(sector + i, (uint8_t *)req->data + i * SECTOR_SIZE,
                           req->op == BLOCK_WRITE);
        if (rc != BLOCK_OK) return rc;
    }
    return BLOCK_OK;
}

static struct block_device *fail_init(const char *step)
{
    kprintf("[sdhci] init stopped at %s\n", step);
    return 0;
}

struct block_device *zynq_sd_init(void)
{
    static struct block_device sd = {.name = "sd0", .execute = execute};
    if (block_find(sd.name)) return &sd;
    rca = 0;
    if (reset(1) != BLOCK_OK || !(r32(PRESENT) & CARD_PRESENT)) return fail_init("reset/card detect");
    w8(HOST, 0); /* legacy speed, one-bit bus, PIO */
    w8(POWER, 0x0f); /* 3.3V */
    w8(TIMEOUT, 0x0e);
    w32(INT_SIGNAL, 0);
    w32(INT_ENABLE, UINT32_MAX);
    if (card_clock(128) != BLOCK_OK || cmd(0, R_NONE, 0, 0) != BLOCK_OK) return fail_init("clock/CMD0");
    uint32_t reply;
    if (cmd(8, R48, 0x1aau, &reply) != BLOCK_OK || (reply & 0xfffu) != 0x1aau) return fail_init("CMD8");
    for (unsigned attempt = 0; ; ++attempt) {
        if (attempt == 1000 || app_cmd(41, 0x40ff8000u, &reply) != BLOCK_OK) return fail_init("ACMD41");
        if (reply & (1u << 31)) break;
    }
    high_capacity = !!(reply & (1u << 30));
    if (cmd(2, R136, 0, 0) != BLOCK_OK || cmd(3, R48, 0, &reply) != BLOCK_OK) return fail_init("CMD2/CMD3");
    rca = reply & 0xffff0000u;
    if (rca == 0 || cmd(9, R136, rca, 0) != BLOCK_OK) return fail_init("CMD9/RCA");
    uint64_t sectors = sector_count();
    if (sectors <= (uint64_t)MONO_SD_ROOT_LBA ||
        cmd(7, R48_BUSY, rca, &reply) != BLOCK_OK || (reply & R1_ERRORS) ||
        wait_mask(PRESENT, INHIBIT_DATA, 0) != BLOCK_OK) return fail_init("CSD/selection");
    if (!high_capacity && (cmd(16, R48, SECTOR_SIZE, &reply) != BLOCK_OK || (reply & R1_ERRORS))) return fail_init("CMD16");
    if (card_clock(4) != BLOCK_OK) return fail_init("data clock");
    sd.blocks = (sectors - (uint64_t)MONO_SD_ROOT_LBA) / SECTORS_PER_BLOCK;
    if (block_register(&sd) != BLOCK_OK) return fail_init("device registration");
    kprintf("[sdhci] initialized Zynq SD0 (PIO)\n");
    return &sd;
}
