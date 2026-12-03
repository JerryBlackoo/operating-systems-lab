#ifndef MONO_BLOCK_H
#define MONO_BLOCK_H

#include <stdint.h>

#define BLOCK_SIZE 4096u

enum block_op { BLOCK_READ, BLOCK_WRITE, BLOCK_FLUSH };
enum { BLOCK_OK = 0, BLOCK_EINVAL = -1, BLOCK_EIO = -2, BLOCK_ETIMEOUT = -3,
       BLOCK_ENOTSUP = -4 };

struct bio_request {
    enum block_op op;
    uint64_t block;
    uint32_t count;
    void *data;
    int status;
    unsigned completed;
    struct bio_request *next;
};

struct block_device {
    const char *name;
    uint64_t blocks;
    int (*execute)(struct block_device *, struct bio_request *);
    void *private_data;
    struct bio_request *head, *tail;
};

void block_init(void);
struct block_device *ramdisk_init(void);
#ifdef MONO_VERIFY
struct block_device *ramdisk_bench_device(void);
#endif
int block_register(struct block_device *dev);
struct block_device *block_find(const char *name);
uint64_t block_capacity(const struct block_device *dev);
/* Synchronous sender over the request queue. completed/status are visible on
 * return; neither driver nor caller may retain a pointer after completion. */
int block_submit(struct block_device *dev, struct bio_request *req);
int block_read(struct block_device *dev, uint64_t block, void *buf);
int block_write(struct block_device *dev, uint64_t block, void *buf);
int block_flush(struct block_device *dev);

#endif
