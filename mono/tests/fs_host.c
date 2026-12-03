#include "fs/bio.h"
#include "fs/fs.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

void kprintf(const char *fmt, ...) { (void)fmt; }
_Noreturn void panic(const char *fmt, ...) { fprintf(stderr, "%s\n", fmt); abort(); }

struct pipe;
void pipe_close(struct pipe *p, int write_end) { (void)p; (void)write_end; abort(); }

uint64_t arch_intr_save(void) { return 1; }
void arch_intr_restore(uint64_t flags) { (void)flags; }

static int fail_writes(struct block_device *dev, struct bio_request *req)
{
    (void)dev;
    if (req->op != BLOCK_READ) return BLOCK_EIO;
    memset(req->data, 0x42, BLOCK_SIZE);
    return BLOCK_OK;
}

static void block_error_test(void)
{
    static struct block_device faulty = { .name = "fixture", .blocks = 2, .execute = fail_writes };
    assert(block_register(&faulty) == 0 && block_find("fixture") == &faulty);
    assert(block_register(&faulty) == BLOCK_EINVAL);
    assert(bio_attach(&faulty) == 0 && bread(2) == 0);
    struct buf *b = bread(1);
    assert(b && b->data[0] == 0x42 && bio_attach(block_find("ram0")) == BLOCK_EINVAL);
    b->data[0] = 0x51;
    assert(bwrite(b) == BLOCK_EIO);
    brelse(b);
    b = bread(1);
    assert(b && b->data[0] == 0x42);
    brelse(b);
    struct bio_request r = { .op = BLOCK_WRITE, .block = UINT64_MAX, .count = 2, .data = b->data };
    assert(block_submit(&faulty, &r) == BLOCK_EINVAL && r.completed);
    assert(block_flush(&faulty) == BLOCK_EIO);
}

static unsigned char fill[BLOCK_SIZE * 8];

static void full_disk_regression(void)
{
    struct fs_dirent entries[BLOCK_SIZE / sizeof(struct fs_dirent)];
    memset(entries, 0, sizeof(entries));
    for (unsigned i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) strcpy(entries[i].name, "occupied");
    int dir = fs_lookup("/tmp");
    assert(fs_write(dir, 0, entries, sizeof(entries)) == (int)sizeof(entries));
    memset(fill, 0x43, sizeof(fill));
    int first = -1;
    int written = 0;
    for (int i = 0; i < 40; i++) {
        char path[20];
        snprintf(path, sizeof(path), "/fill%02d", i);
        int node = fs_create(path, 1);
        assert(node >= 0);
        if (first < 0) first = node;
        written = fs_write(node, 0, fill, sizeof(fill));
        if (written < (int)sizeof(fill)) break;
    }
    assert(written > 0 && written < (int)sizeof(fill));
    for (int i = 0; i < FS_MAX_INODES + 2; i++) assert(fs_create("/tmp/retry", 1) == -1);
    assert(fs_lookup("/tmp/retry") == -1);
    unsigned char c;
    assert(fs_read(first, 0, &c, 1) == 1 && c == 0x43);
    assert(fs_truncate(first) == 0);
    int recovered = fs_create("/tmp/retry", 1);
    assert(recovered >= 0 && fs_lookup("/tmp/retry") == recovered);
}

static void mount_regression(void)
{
    bio_init();
    fs_init();
    int ino = fs_create("/retained", 1);
    assert(ino >= 0 && fs_write(ino, 0, "yes", 3) == 3);
    struct block_device *ram = bio_device();
    unsigned char bitmap[BLOCK_SIZE];
    assert(block_read(ram, 1, bitmap) == 0);
    bitmap[(unsigned)ino / 8] &= (uint8_t)~(1u << (ino % 8));
    assert(block_write(ram, 1, bitmap) == 0);
    assert(bio_attach(ram) == 0 && fs_mount() == 0);
    assert(block_read(ram, 1, bitmap) == 0 && (bitmap[(unsigned)ino / 8] & (1u << (ino % 8))));
    char out[3];
    assert(fs_lookup("/retained") == ino && fs_read(ino, 0, out, 3) == 3 && memcmp(out, "yes", 3) == 0);

    assert(block_read(ram, 0, bitmap) == 0);
    bitmap[0] ^= 0xff;
    unsigned char old = bitmap[0];
    assert(block_write(ram, 0, bitmap) == 0);
    assert(bio_attach(ram) == 0 && fs_mount() != 0);
    assert(block_read(ram, 0, bitmap) == 0 && bitmap[0] == old);
}

int main(void)
{
    bio_init();
    block_error_test();
    bio_init();
    assert(bread(RAMDISK_BLOCKS) == 0 && bread(UINT32_MAX) == 0);
    struct buf *b = bread(200);
    assert(bio_misses() == 1 && bio_hits() == 0);
    struct buf *same = bread(200);
    assert(same == b && bio_hits() == 1 && bio_misses() == 1);
    brelse(same);
    b->data[0] = 0x53;
    bwrite(b);
    struct buf *pinned[NBUF - 1];
    for (uint32_t n = 0; n < NBUF - 1; n++) {
        pinned[n] = bread(n);
        assert(pinned[n] != 0);
    }
    assert(bread(NBUF) == 0);
    for (uint32_t n = 0; n < NBUF - 1; n++) brelse(pinned[n]);
    for (uint32_t n = NBUF; n < 3 * NBUF; n++) {
        struct buf *tmp = bread(n);
        assert(tmp && b->data[0] == 0x53 && b->blockno == 200);
        brelse(tmp);
    }
    brelse(b);
    for (uint32_t n = 3 * NBUF; n <= 4 * NBUF; n++) brelse(bread(n));
    assert(bio_writes() == 1);  /* No extra disk copy when a clean cache entry is evicted. */
    b = bread(200);
    assert(b && b->data[0] == 0x53);
    brelse(b);

    bio_init();
    fs_init();
    int file = fs_create("/tmp/boundary", 1);
    char data[32] = {0};
    assert(file >= 0);
    assert(fs_write(file, 0, "012345", 6) == 6);
    assert(fs_read(file, 3, data, UINT32_MAX) == 3);
    assert(memcmp(data, "345", 3) == 0 && data[3] == 0);
    assert(fs_write(-1, 0, "x", 1) == -1);
    assert(fs_write(FS_MAX_INODES - 1, 0, "x", 1) == -1);
    assert(fs_write(file, UINT32_MAX, "x", 1) == 0);
    assert(fs_create(NULL, 1) == -1 && fs_create("/tmp/invalid", 3) == -1);
    assert(fs_write(file, 8 * BLOCK_SIZE - 2, "abcd", 4) == 4);
    assert(fs_read(file, 8 * BLOCK_SIZE - 2, data, 4) == 4 && memcmp(data, "abcd", 4) == 0);
    assert(fs_write(file, FS_MAX_FILE_SIZE - 2, "xyzz", 4) == 2);
    assert(fs_read(file, FS_MAX_FILE_SIZE - 2, data, sizeof(data)) == 2);
    assert(data[0] == 'x' && data[1] == 'y');
    assert(fs_read(file, BLOCK_SIZE + 1, data, 8) == 8);
    for (int i = 0; i < 8; i++) assert(data[i] == 0);
    assert(fs_truncate(file) == 0);
    assert(fs_read(file, 0, data, sizeof(data)) == 0);
    full_disk_regression();
    mount_regression();
    puts("PASS: FS bounds, short write, sparse read, full-disk rollback, and pinned buffer cache");
    return 0;
}
