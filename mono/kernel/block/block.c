#include "block/block.h"

#include "arch.h"
#include "lib/string.h"
#include "trace/trace.h"

#define MAX_BLOCK_DEVICES 8
static struct block_device *devices[MAX_BLOCK_DEVICES];

void block_init(void)
{
    memset(devices, 0, sizeof(devices));
}

struct block_device *block_find(const char *name)
{
    if (name) {
        for (unsigned i = 0; i < MAX_BLOCK_DEVICES; ++i) {
            if (devices[i] && strcmp(devices[i]->name, name) == 0) {
                return devices[i];
            }
        }
    }
    return 0;
}

int block_register(struct block_device *dev)
{
    if (!dev || !dev->name || !*dev->name || !dev->blocks ||
        !dev->execute || block_find(dev->name)) {
        return BLOCK_EINVAL;
    }
    for (unsigned i = 0; i < MAX_BLOCK_DEVICES; ++i) {
        if (!devices[i]) {
            dev->head = dev->tail = 0;
            devices[i] = dev;
            return BLOCK_OK;
        }
    }
    return BLOCK_EINVAL;
}

uint64_t block_capacity(const struct block_device *dev)
{
    return dev ? dev->blocks : 0;
}

static int request_valid(const struct block_device *dev, const struct bio_request *req)
{
    if (!dev || !dev->execute) {
        return 0;
    }
    if (req->op == BLOCK_FLUSH) {
        return !req->count && !req->data;
    }
    return (req->op == BLOCK_READ || req->op == BLOCK_WRITE) &&
           req->data && req->count && req->block < dev->blocks &&
           req->count <= dev->blocks - req->block &&
           req->count <= UINT32_MAX / BLOCK_SIZE;
}

int block_submit(struct block_device *dev, struct bio_request *req)
{
    if (!req) {
        return BLOCK_EINVAL;
    }
    req->next = 0;
    req->completed = 0;
    if (!request_valid(dev, req)) {
        req->completed = 1;
        return req->status = BLOCK_EINVAL;
    }
    uint64_t flags = arch_intr_save();
    if (dev->tail) {
        dev->tail->next = req;
    } else {
        dev->head = req;
    }
    dev->tail = req;
    while (dev->head) {
        struct bio_request *next = dev->head;
        dev->head = next->next;
        if (!dev->head) {
            dev->tail = 0;
        }
        uint64_t started = trace_now();
        next->status = dev->execute(dev, next);
        enum trace_kind kind = next->op == BLOCK_READ ? TRACE_IO_READ :
                               next->op == BLOCK_WRITE ? TRACE_IO_WRITE : TRACE_IO_FLUSH;
        trace_end(kind, started, next->status == 0 ? (uint64_t)next->count * BLOCK_SIZE : 0);
        next->completed = 1;
    }
    arch_intr_restore(flags);
    return req->status;
}

int block_read(struct block_device *dev, uint64_t block, void *buf)
{
    struct bio_request req = {BLOCK_READ, block, 1, buf, 0, 0, 0};
    return block_submit(dev, &req);
}

int block_write(struct block_device *dev, uint64_t block, void *buf)
{
    struct bio_request req = {BLOCK_WRITE, block, 1, buf, 0, 0, 0};
    return block_submit(dev, &req);
}

int block_flush(struct block_device *dev)
{
    struct bio_request req = {.op = BLOCK_FLUSH};
    return block_submit(dev, &req);
}
