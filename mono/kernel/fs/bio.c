#include "fs/bio.h"

#include "lib/kprintf.h"
#include "lib/string.h"

static struct block_device *disk;
static struct buf buffers[NBUF];
static uint32_t use_clock;
static uint32_t hit_count;
static uint32_t miss_count;
static uint32_t write_count;

int bio_attach(struct block_device *dev)
{
    if (!dev) {
        return BLOCK_EINVAL;
    }
    for (int i = 0; i < NBUF; ++i) {
        if (buffers[i].pins) {
            return BLOCK_EINVAL;
        }
    }
    disk = dev;
    memset(buffers, 0, sizeof(buffers));
    use_clock = 1;
    hit_count = miss_count = write_count = 0;
    return BLOCK_OK;
}

struct block_device *bio_device(void)
{
    return disk;
}

void bio_init(void)
{
    block_init();
    KASSERT(bio_attach(ramdisk_init()) == BLOCK_OK);
}

static struct buf *find_buf(uint32_t blockno)
{
    for (int i = 0; i < NBUF; i++) {
        if (buffers[i].valid != 0 && buffers[i].blockno == blockno) {
            buffers[i].last_use = ++use_clock;
            hit_count++;
            return &buffers[i];
        }
    }
    return 0;
}

static struct buf *evict_buf(void)
{
    struct buf *best = 0;

    for (int i = 0; i < NBUF; i++) {
        if (buffers[i].pins != 0) {
            continue;
        }
        if (buffers[i].valid == 0) {
            return &buffers[i];
        }
        if (best == 0 || (use_clock - buffers[i].last_use) > (use_clock - best->last_use)) {
            best = &buffers[i];
        }
    }
    return best;
}

struct buf *bread(uint32_t blockno)
{
    if (blockno >= block_capacity(disk)) {
        return 0;
    }
    struct buf *b = find_buf(blockno);

    if (b != 0) {
        b->pins++;
        return b;
    }
    b = evict_buf();
    if (b == 0) {
        return 0;
    }
    b->valid = 0;
    if (block_read(disk, blockno, b->data) != BLOCK_OK) {
        return 0;
    }
    b->pins = 1;
    b->blockno = blockno;
    b->valid = 1;
    b->last_use = ++use_clock;
    miss_count++;
    return b;
}

int bwrite(struct buf *b)
{
    if (!b || !b->valid || !b->pins) {
        return BLOCK_EINVAL;
    }
    int err = block_write(disk, b->blockno, b->data);
    if (err != BLOCK_OK) {
        b->valid = 0; /* do not later serve data the device failed to commit */
    } else {
        write_count++;
    }
    return err;
}

void brelse(struct buf *b)
{
    if (b != 0 && b->pins != 0) {
        b->pins--;
    }
}

void bio_selftest(void)
{
    struct buf *b = bread(200);

    KASSERT(b);
    memset(b->data, 0, BLOCK_SIZE);
    memcpy(b->data, "OSLAB-BIO", 9);
    KASSERT(bwrite(b) == BLOCK_OK);
    brelse(b);

    b = bread(200);
    KASSERT(b);
    if (memcmp(b->data, "OSLAB-BIO", 9) != 0) {
        kprintf("[bio] pattern rw FAILED\n");
    } else {
        kprintf("[bio] pattern rw ok; hit=%d miss=%d\n",
                (int)hit_count, (int)miss_count);
    }
    brelse(b);
}

uint32_t bio_hits(void)
{
    return hit_count;
}

uint32_t bio_misses(void)
{
    return miss_count;
}

uint32_t bio_writes(void)
{
    return write_count;
}
