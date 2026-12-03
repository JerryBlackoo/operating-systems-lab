#include "block/block.h"

#include "fs/bio.h"
#include "lib/string.h"

static uint8_t storage[RAMDISK_BLOCKS * BLOCK_SIZE];

static int execute(struct block_device *dev, struct bio_request *req)
{
    (void)dev;
    if (req->op == BLOCK_FLUSH) {
        return BLOCK_OK; /* writes are already visible in RAM, not persistent */
    }
    uint8_t *at = storage + req->block * BLOCK_SIZE;
    uint32_t len = req->count * BLOCK_SIZE;
    if (req->op == BLOCK_READ) {
        memcpy(req->data, at, len);
    } else {
        memcpy(at, req->data, len);
    }
    return BLOCK_OK;
}

struct block_device *ramdisk_init(void)
{
    static struct block_device dev = {"ram0", RAMDISK_BLOCKS, execute, 0, 0, 0};
    memset(storage, 0, sizeof(storage));
    return block_register(&dev) == BLOCK_OK ? &dev : 0;
}
