#include "fs/bio.h"
#include "fs/fs.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void kprintf(const char *fmt, ...) { (void)fmt; }

int main(void)
{
    bio_init();
    assert(bread(RAMDISK_BLOCKS) == 0 && bread(UINT32_MAX) == 0);
    struct buf *b = bread(200);
    b->data[0] = 0x53;
    bwrite(b);
    for (uint32_t n = 0; n <= NBUF; n++) {
        assert(bread(n) != 0);
    }
    assert(bread(200)->data[0] == 0x53);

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
    assert(fs_write(file, 8 * BLOCK_SIZE - 2, "abcd", 4) == 2);
    assert(fs_read(file, 8 * BLOCK_SIZE - 2, data, sizeof(data)) == 2);
    assert(data[0] == 'a' && data[1] == 'b');
    assert(fs_read(file, BLOCK_SIZE + 1, data, 8) == 8);
    for (int i = 0; i < 8; i++) assert(data[i] == 0);
    assert(fs_truncate(file) == 0);
    assert(fs_read(file, 0, data, sizeof(data)) == 0);
    puts("PASS: FS bounds, short write, sparse read, and buffer cache eviction");
    return 0;
}
