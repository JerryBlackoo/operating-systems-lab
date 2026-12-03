#include "fs/fs.h"

#include "fs/bio.h"
#include "ipc/pipe.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "shared/abi/syscall.h"

#define SUPER_BLOCK 0
#define INODE_BITMAP_BLOCK 1
#define DATA_BITMAP_BLOCK 2
#define INODE_TABLE_BLOCK 3
#define DATA_START_BLOCK 4
#define DIRECT_COUNT FS_DIRECT_COUNT
#define INDIRECT_COUNT (BLOCK_SIZE / sizeof(uint32_t))
#define FILE_CAPACITY FS_MAX_FILE_SIZE

_Static_assert(FS_MAX_INODES * sizeof(struct fs_inode) <= BLOCK_SIZE, "inode table exceeds its block");
_Static_assert(DIRECT_COUNT == sizeof(((struct fs_inode *)0)->direct) / sizeof(uint32_t), "direct block count mismatch");

struct fs_super {
    uint32_t magic;
    uint32_t nblocks;
    uint32_t ninodes;
    uint32_t inode_bitmap;
    uint32_t data_bitmap;
    uint32_t inode_start;
    uint32_t data_start;
    uint32_t version;
};

static struct fs_super super;
static struct file files[FS_MAX_FILES];

/* Filesystem calls are serialized on one core and hold at most two pins.
 * Invalid data-block numbers are checked before crossing this boundary. */
static struct buf *fs_bread(uint32_t block)
{
    return bread(block);
}

static int bit_test(const uint8_t *map, uint32_t bit)
{
    return (map[bit / 8] >> (bit % 8)) & 1;
}

static void bit_set(uint8_t *map, uint32_t bit)
{
    map[bit / 8] |= (uint8_t)(1u << (bit % 8));
}

static void inode_read(uint32_t ino, struct fs_inode *out)
{
    struct buf *b;

    /* inode 号来自目录项；目录数据可被用户写入，不能越界访问 inode 表。 */
    if (ino >= FS_MAX_INODES) {
        memset(out, 0, sizeof(*out));
        return;
    }
    b = fs_bread(INODE_TABLE_BLOCK);
    if (!b) {
        memset(out, 0, sizeof(*out));
        return;
    }
    memcpy(out, b->data + ino * sizeof(struct fs_inode), sizeof(*out));
    brelse(b);
}

static int inode_write(uint32_t ino, const struct fs_inode *in)
{
    if (ino >= FS_MAX_INODES) return -1;
    struct buf *b = fs_bread(INODE_TABLE_BLOCK);
    if (!b) return -1;
    memcpy(b->data + ino * sizeof(struct fs_inode), in, sizeof(*in));
    int ret = bwrite(b);
    brelse(b);
    return ret;
}

static int inode_alloc(int type, int parent, unsigned mode)
{
    struct buf *b = fs_bread(INODE_BITMAP_BLOCK);
    int ino = -1;
    if (!b) return -1;

    for (uint32_t i = 0; i < super.ninodes; i++) {
        if (bit_test(b->data, i) == 0) {
            bit_set(b->data, i);
            if (bwrite(b) == 0) ino = (int)i;
            break;
        }
    }
    brelse(b);

    if (ino >= 0) {
        struct fs_inode in;
        memset(&in, 0, sizeof(in));
        in.type = (uint16_t)type;
        in.nlink = 1;
        in.mode = (uint16_t)(mode & 0777u);
        in.parent = (uint16_t)parent;
        if (inode_write((uint32_t)ino, &in) != 0) return -1;
    }
    return ino;
}

static int block_alloc(void)
{
    struct buf *b = fs_bread(DATA_BITMAP_BLOCK);
    int block = -1;
    if (!b) return -1;

    for (uint32_t i = 0; i < super.nblocks - super.data_start; i++) {
        if (bit_test(b->data, i) == 0) {
            bit_set(b->data, i);
            if (bwrite(b) == 0) block = (int)(super.data_start + i);
            break;
        }
    }
    brelse(b);

    if (block >= 0) {
        struct buf *z = fs_bread((uint32_t)block);
        if (!z) return -1;
        memset(z->data, 0, BLOCK_SIZE);
        int ret = bwrite(z);
        brelse(z);
        if (ret != 0) return -1;
    }
    return block;
}

static void block_free(uint32_t block)
{
    struct buf *b;
    uint32_t bit;

    if (block < super.data_start || block >= super.nblocks) {
        return;
    }
    b = fs_bread(DATA_BITMAP_BLOCK);
    if (!b) return;
    bit = block - super.data_start;
    b->data[bit / 8] &= (uint8_t)~(1u << (bit % 8));
    bwrite(b);
    brelse(b);
}

static int block_valid(uint32_t block)
{
    return block >= super.data_start && block < super.nblocks;
}

static int file_block(const struct fs_inode *in, uint32_t index, uint32_t *out)
{
    uint32_t block = 0;
    if (index < DIRECT_COUNT) {
        block = in->direct[index];
    } else if (index - DIRECT_COUNT >= INDIRECT_COUNT) {
        return -1;
    } else if (in->indirect) {
        if (!block_valid(in->indirect)) return -1;
        struct buf *b = fs_bread(in->indirect);
        if (!b) return -1;
        memcpy(&block, b->data + (index - DIRECT_COUNT) * sizeof(block), sizeof(block));
        brelse(b);
    }
    if (block && !block_valid(block)) return -1;
    *out = block;
    return 0;
}

static int file_add_block(struct fs_inode *in, uint32_t index, uint32_t block)
{
    if (index < DIRECT_COUNT) {
        in->direct[index] = block;
        return 0;
    }
    int fresh = 0;
    if (!in->indirect) {
        int table = block_alloc();
        if (table < 0) return -1;
        in->indirect = (uint32_t)table;
        fresh = 1;
    }
    struct buf *b = fs_bread(in->indirect);
    if (!b) {
        if (fresh) { block_free(in->indirect); in->indirect = 0; }
        return -1;
    }
    memcpy(b->data + (index - DIRECT_COUNT) * sizeof(block), &block, sizeof(block));
    int rc = bwrite(b);
    brelse(b);
    if (rc != 0 && fresh) {
        block_free(in->indirect);
        in->indirect = 0;
    }
    return rc;
}

static void free_inode_blocks(const struct fs_inode *in)
{
    if (block_valid(in->indirect)) {
        struct buf *b = fs_bread(in->indirect);
        if (!b) return;
        for (unsigned i = 0; i < INDIRECT_COUNT; ++i) {
            uint32_t block;
            memcpy(&block, b->data + i * sizeof(block), sizeof(block));
            if (block && block != in->indirect) block_free(block);
        }
        brelse(b);
        block_free(in->indirect);
    }
    for (unsigned i = 0; i < DIRECT_COUNT; ++i) {
        if (in->direct[i]) block_free(in->direct[i]);
    }
}

int fs_read(int ino, uint32_t off, void *dst, uint32_t len)
{
    struct fs_inode in;
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0;

    inode_read((uint32_t)ino, &in);
    if (in.type == 0 || in.size > FILE_CAPACITY) {
        return -1;
    }
    if (off >= in.size) {
        return 0;
    }
    if (len > in.size - off) {
        len = in.size - off;
    }

    while (done < len) {
        uint32_t block_index = (off + done) / BLOCK_SIZE;
        uint32_t block_off = (off + done) % BLOCK_SIZE;
        uint32_t n = len - done;

        if (n > BLOCK_SIZE - block_off) {
            n = BLOCK_SIZE - block_off;
        }
        uint32_t block;
        if (file_block(&in, block_index, &block) != 0) return done ? (int)done : -1;
        if (!block) {
            /* 多 fd 场景下 O_TRUNC 后另一 fd 从高偏移继续写会留下洞；
             * 洞按零页读取，而不是当成 EOF。 */
            memset(out + done, 0, n);
            done += n;
            continue;
        }
        struct buf *b = fs_bread(block);
        if (!b) return done ? (int)done : -1;
        memcpy(out + done, b->data + block_off, n);
        brelse(b);
        done += n;
    }
    return (int)done;
}

int fs_write(int ino, uint32_t off, const void *src, uint32_t len)
{
    struct fs_inode in;
    const uint8_t *input = (const uint8_t *)src;
    uint32_t done = 0;
    int allocated = 0;

    inode_read((uint32_t)ino, &in);
    if (in.type == 0 || in.size > FILE_CAPACITY) {
        return -1;
    }
    if (off >= FILE_CAPACITY) {
        return 0;
    }
    if (len > FILE_CAPACITY - off) {
        len = FILE_CAPACITY - off;
    }
    while (done < len) {
        uint32_t block_index = (off + done) / BLOCK_SIZE;
        uint32_t block_off = (off + done) % BLOCK_SIZE;
        uint32_t n = len - done;

        uint32_t block;
        if (file_block(&in, block_index, &block) != 0) {
            return done ? (int)done : -1;
        }
        int fresh = 0;
        if (!block) {
            int data = block_alloc();
            if (data < 0) break;
            block = (uint32_t)data;
            fresh = 1;
        }
        if (n > BLOCK_SIZE - block_off) n = BLOCK_SIZE - block_off;
        struct buf *b = fs_bread(block);
        if (!b) {
            if (fresh) block_free(block);
            break;
        }
        memcpy(b->data + block_off, input + done, n);
        int rc = bwrite(b);
        brelse(b);
        if (rc != 0 || (fresh && file_add_block(&in, block_index, block) != 0)) {
            if (fresh) block_free(block);
            break;
        }
        allocated |= fresh;
        done += n;
    }

    /* 实际写入后回写 inode：文件变大，或本次为已有文件内的“洞”
     * 分配了新块（direct[] 变化）时都必须持久化。只按大小判断会
     * 丢掉新块号并泄漏该块。 */
    if (done > 0 && (allocated != 0 || off + done > in.size)) {
        if (off + done > in.size) {
            in.size = off + done;
        }
        if (inode_write((uint32_t)ino, &in) != 0) return -1;
    }
    return (int)done;
}

int fs_truncate(int ino)
{
    struct fs_inode in;

    inode_read((uint32_t)ino, &in);
    if (in.type != 1) {
        return -1;
    }
    struct fs_inode old = in;
    memset(in.direct, 0, sizeof(in.direct));
    in.indirect = 0;
    in.size = 0;
    if (inode_write((uint32_t)ino, &in) != 0) return -1;
    free_inode_blocks(&old);
    return 0;
}

int fs_readdir(int ino, uint32_t index, struct fs_dirent *out)
{
    struct fs_inode in;

    inode_read((uint32_t)ino, &in);
    if (in.type != 2 || index >= in.size / sizeof(*out)) {
        return -1;
    }
    return fs_read(ino, index * sizeof(*out), out, sizeof(*out)) == (int)sizeof(*out) ? 0 : -1;
}

int fs_is_dir(int ino)
{
    struct fs_inode in;

    inode_read((uint32_t)ino, &in);
    return in.type == 2;
}

int fs_lookup_at(int dir, const char *name)
{
    struct fs_dirent de;
    struct fs_inode in;

    inode_read((uint32_t)dir, &in);
    for (uint32_t index = 0; index * sizeof(de) < in.size; index++) {
        if (fs_readdir(dir, index, &de) != 0) {
            break;
        }
        if (de.name[0] && strncmp(de.name, name, sizeof(de.name)) == 0) {
            return de.ino < FS_MAX_INODES ? (int)de.ino : -1;
        }
    }
    return -1;
}

static int dir_add(int dir, const char *name, uint32_t ino)
{
    struct fs_inode in;
    struct fs_dirent de;

    inode_read((uint32_t)dir, &in);
    if (in.type != 2 || in.size % sizeof(de) != 0) {
        return -1;
    }
    uint32_t at = in.size;
    for (uint32_t i = 0; i < in.size / sizeof(de); ++i) {
        if (fs_readdir(dir, i, &de) != 0) {
            return -1;
        }
        if (!de.name[0]) {
            at = i * (uint32_t)sizeof(de);
            break;
        }
    }
    if (at > FILE_CAPACITY - sizeof(de)) {
        return -1;
    }
    memset(&de, 0, sizeof(de));
    strncpy(de.name, name, sizeof(de.name) - 1);
    de.ino = ino;
    return fs_write(dir, at, &de, sizeof(de)) == (int)sizeof(de) ? 0 : -1;
}

int fs_lookup(const char *path)
{
    int current_ino = 0;
    const char *p = path;
    int trailing_slash = 0;

    if (path == 0 || path[0] != '/') {
        return -1;
    }
    while (*p != '\0') {
        char name[28];
        int n = 0;

        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            trailing_slash = 1;
            break;
        }
        while (*p != '\0' && *p != '/' && n < (int)sizeof(name) - 1) {
            name[n++] = *p++;
        }
        /* 单个路径分量超长：直接拒绝，避免截断后匹配到另一个文件。 */
        if (*p != '\0' && *p != '/') {
            return -1;
        }
        name[n] = '\0';
        current_ino = fs_lookup_at(current_ino, name);
        if (current_ino < 0) {
            return -1;
        }
    }
    /* 尾随 '/' 只能用于目录；"/motd/" 不能解析成普通文件。 */
    if (trailing_slash != 0 && fs_is_dir(current_ino) == 0) {
        return -1;
    }
    return current_ino;
}

static int split_parent(const char *path, char *parent, char *name)
{
    const char *last = 0;
    uint64_t len = strlen(path);

    for (uint64_t i = 0; i < len; i++) {
        if (path[i] == '/') {
            last = &path[i];
        }
    }
    if (last == 0 || last[1] == '\0') {
        return -1;
    }
    uint64_t parent_len = (uint64_t)(last - path);
    if (parent_len == 0) {
        parent[0] = '/';
        parent[1] = '\0';
    } else {
        if (parent_len >= 64) {
            return -1;
        }
        memcpy(parent, path, parent_len);
        parent[parent_len] = '\0';
    }
    /* 目录项名字段固定 28 字节（含结尾 '\0'），超长名字直接拒绝，
     * 否则截断后可能与已有目录项重名。 */
    if (strlen(last + 1) >= sizeof(((struct fs_dirent *)0)->name)) {
        return -1;
    }
    strncpy(name, last + 1, 27);
    name[27] = '\0';
    return 0;
}

int fs_node(int ino, struct fs_inode *out)
{
    inode_read((uint32_t)ino, out);
    return out->type != 0 ? 0 : -1;
}

static int inode_free(uint32_t ino)
{
    struct fs_inode empty;
    memset(&empty, 0, sizeof(empty));
    if (inode_write(ino, &empty) != 0) return -1;
    struct buf *b = fs_bread(INODE_BITMAP_BLOCK);
    if (!b) return -1;
    b->data[ino / 8] &= (uint8_t)~(1u << (ino % 8));
    int rc = bwrite(b);
    brelse(b);
    return rc;
}

int fs_create(const char *path, int type)
{
    char parent[64];
    char name[28];
    int parent_ino;
    int ino;

    if (path == 0 || (type != 1 && type != 2)) {
        return -1;
    }
    ino = fs_lookup(path);
    if (ino >= 0) {
        struct fs_inode existing;
        inode_read((uint32_t)ino, &existing);
        return existing.type == type ? ino : -1;
    }
    if (split_parent(path, parent, name) != 0) {
        return -1;
    }
    parent_ino = fs_lookup(parent);
    if (parent_ino < 0 || fs_is_dir(parent_ino) == 0) {
        return -1;
    }

    return fs_create_at(parent_ino, name, type, type == 2 ? 0755u : 0644u);
}

static int name_valid(const char *name)
{
    if (!name || !*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }
    for (unsigned i = 0; i < sizeof(((struct fs_dirent *)0)->name); ++i) {
        if (name[i] == '/') {
            return 0;
        }
        if (!name[i]) {
            return 1;
        }
    }
    return 0;
}

int fs_create_at(int parent, const char *name, int type, unsigned mode)
{
    if (!name_valid(name) || !fs_is_dir(parent) || (type != 1 && type != 2) ||
        fs_lookup_at(parent, name) >= 0) {
        return -1;
    }
    int ino = inode_alloc(type, parent, mode);
    if (ino < 0) {
        return -1;
    }
    if (dir_add(parent, name, (uint32_t)ino) != 0) {
        inode_free((uint32_t)ino);
        return -1;
    }
    return ino;
}

static int dir_slot(int dir, const char *name)
{
    struct fs_inode in;
    if (fs_node(dir, &in) != 0 || in.type != 2) {
        return -1;
    }
    for (uint32_t i = 0; i < in.size / sizeof(struct fs_dirent); ++i) {
        struct fs_dirent de;
        if (fs_readdir(dir, i, &de) != 0) {
            return -1;
        }
        if (de.name[0] && strncmp(de.name, name, sizeof(de.name)) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int dir_replace(int dir, int slot, const char *name, int ino)
{
    struct fs_dirent de = {{0}, 0};
    if (name) {
        strncpy(de.name, name, sizeof(de.name) - 1);
        de.ino = (uint32_t)ino;
    }
    uint32_t off = (uint32_t)slot * sizeof(de);
    return fs_write(dir, off, &de, sizeof(de)) == (int)sizeof(de) ? 0 : -1;
}

void fs_reclaim_unlinked(int ino)
{
    struct fs_inode in;
    if (ino <= 0 || fs_node(ino, &in) != 0 || in.nlink) {
        return;
    }
    if (inode_free((uint32_t)ino) == 0) free_inode_blocks(&in);
}

int fs_unlink_at(int parent, const char *name, int directory)
{
    if (!name_valid(name)) {
        return OS_EINVAL;
    }
    int slot = dir_slot(parent, name);
    int ino = fs_lookup_at(parent, name);
    struct fs_inode in;
    if (slot < 0 || ino <= 0 || fs_node(ino, &in) != 0) {
        return OS_ENOENT;
    }
    if ((in.type == 2) != directory) {
        return OS_EINVAL;
    }
    if (directory) {
        for (uint32_t i = 0; i < in.size / sizeof(struct fs_dirent); ++i) {
            struct fs_dirent entry;
            if (fs_readdir(ino, i, &entry) != 0 || entry.name[0]) {
                return OS_EBUSY;
            }
        }
    }
    if (dir_replace(parent, slot, 0, 0) != 0) {
        return OS_EIO;
    }
    in.nlink = 0;
    return inode_write((uint32_t)ino, &in) == 0 ? ino : OS_EIO;
}

int fs_rename_at(int from, const char *oldname, int to, const char *newname)
{
    if (!name_valid(oldname) || !name_valid(newname) || !fs_is_dir(to)) {
        return OS_EINVAL;
    }
    int slot = dir_slot(from, oldname);
    int ino = fs_lookup_at(from, oldname);
    struct fs_inode in;
    if (slot < 0 || ino <= 0 || fs_node(ino, &in) != 0) {
        return OS_ENOENT;
    }
    if (from == to && strcmp(oldname, newname) == 0) {
        return 0;
    }
    if (fs_lookup_at(to, newname) >= 0) {
        return OS_EEXIST; /* explicit non-replacing rename for Mono */
    }
    if (in.type == 2) {
        int at = to;
        for (unsigned i = 0; at != 0; ++i) {
            struct fs_inode ancestor;
            if (i == FS_MAX_INODES || at == ino ||
                fs_node(at, &ancestor) != 0 || ancestor.type != 2) {
                return OS_EINVAL;
            }
            at = ancestor.parent;
        }
    }
    if (from == to) {
        return dir_replace(from, slot, newname, ino) == 0 ? 0 : OS_EIO;
    }
    if (dir_add(to, newname, (uint32_t)ino) != 0) {
        return OS_EIO;
    }
    if (dir_replace(from, slot, 0, 0) != 0) {
        int newslot = dir_slot(to, newname);
        if (newslot >= 0) {
            (void)dir_replace(to, newslot, 0, 0);
        }
        return OS_EIO;
    }
    in.parent = (uint16_t)to;
    return inode_write((uint32_t)ino, &in) == 0 ? 0 : OS_EIO;
}

int fs_mkdir(const char *path)
{
    /* mkdir 的语义是「新建」：已存在（目录或文件）都应失败，
     * 不能复用 fs_create 对 O_CREATE 的幂等行为。 */
    if (fs_lookup(path) >= 0) {
        return -1;
    }
    return fs_create(path, 2);
}

void fs_init(void)
{
    struct buf *b;
    KASSERT(bio_device() && strcmp(bio_device()->name, "ram0") == 0);

    memset(&super, 0, sizeof(super));
    super.magic = FS_MAGIC;
    super.version = FS_VERSION;
    super.nblocks = RAMDISK_BLOCKS;
    super.ninodes = FS_MAX_INODES;
    super.inode_bitmap = INODE_BITMAP_BLOCK;
    super.data_bitmap = DATA_BITMAP_BLOCK;
    super.inode_start = INODE_TABLE_BLOCK;
    super.data_start = DATA_START_BLOCK;

    b = fs_bread(SUPER_BLOCK);
    KASSERT(b);
    memset(b->data, 0, BLOCK_SIZE);
    memcpy(b->data, &super, sizeof(super));
    KASSERT(bwrite(b) == 0);
    brelse(b);

    b = fs_bread(INODE_BITMAP_BLOCK);
    KASSERT(b);
    memset(b->data, 0, BLOCK_SIZE);
    KASSERT(bwrite(b) == 0);
    brelse(b);

    b = fs_bread(DATA_BITMAP_BLOCK);
    KASSERT(b);
    memset(b->data, 0, BLOCK_SIZE);
    KASSERT(bwrite(b) == 0);
    brelse(b);

    b = fs_bread(INODE_TABLE_BLOCK);
    KASSERT(b);
    memset(b->data, 0, BLOCK_SIZE);
    KASSERT(bwrite(b) == 0);
    brelse(b);

    /* root inode */
    b = fs_bread(INODE_BITMAP_BLOCK);
    KASSERT(b);
    bit_set(b->data, 0);
    KASSERT(bwrite(b) == 0);
    brelse(b);

    struct fs_inode root;
    memset(&root, 0, sizeof(root));
    root.type = 2;
    root.nlink = 1;
    root.mode = 0755;
    KASSERT(inode_write(0, &root) == 0);

    int motd = fs_create("/motd", 1);
    if (motd >= 0) {
        static const char text[] =
            "Welcome to operating-systems-lab\n"
            "This is a teaching OS on RISC-V and ARM Zynq-7010.\n";
        fs_write(motd, 0, text, sizeof(text) - 1);
    }
    fs_mkdir("/tmp");
    kprintf("[fs] formatted: %d blocks, %d inodes, root ready\n",
            RAMDISK_BLOCKS, FS_MAX_INODES);
}

/* Boot-only validation scratch. Check the complete reachable tree before any
 * repair; this is consistency checking, not replay of a journal. */
static struct {
    struct fs_inode inodes[FS_MAX_INODES];
    uint8_t data[BLOCK_SIZE], inuse[BLOCK_SIZE];
    uint8_t queue[FS_MAX_INODES];
} scan;

static int claim_block(uint32_t b)
{
    if (!b) return 0;
    if (!block_valid(b)) return -1;
    uint32_t i = b - DATA_START_BLOCK;
    if (bit_test(scan.data, i)) return -1; /* no aliases across files */
    bit_set(scan.data, i);
    return 0;
}

static int scan_inode_blocks(const struct fs_inode *in)
{
    for (unsigned i = 0; i < DIRECT_COUNT; ++i) {
        if (claim_block(in->direct[i]) != 0) return -1;
    }
    if (!in->indirect) return 0;
    if (claim_block(in->indirect) != 0) return -1;
    struct buf *table = bread(in->indirect);
    if (!table) return -1;
    int rc = 0;
    for (unsigned i = 0; i < INDIRECT_COUNT; ++i) {
        uint32_t b;
        memcpy(&b, table->data + i * sizeof(b), sizeof(b));
        if (claim_block(b) != 0) {
            rc = -1;
            break;
        }
    }
    brelse(table);
    return rc;
}

static int valid_tree(void)
{
    unsigned tail = 1;
    scan.queue[0] = 0;
    bit_set(scan.inuse, 0);
    if (scan.inodes[0].type != 2 || scan.inodes[0].parent) return -1;
    for (unsigned first = 0; first < tail; ++first) {
        unsigned ino = scan.queue[first];
        const struct fs_inode *in = &scan.inodes[ino];
        if ((in->type != 1 && in->type != 2) || in->nlink != 1 ||
            in->size > FILE_CAPACITY || (in->mode & ~0777u) ||
            scan_inode_blocks(in) != 0) {
            return -1;
        }
        if (in->type != 2) continue;
        if (in->size % sizeof(struct fs_dirent) ||
            in->size > FS_MAX_INODES * sizeof(struct fs_dirent)) {
            return -1;
        }
        struct fs_dirent names[FS_MAX_INODES];
        unsigned count = in->size / sizeof(struct fs_dirent);
        if (fs_read((int)ino, 0, names, in->size) != (int)in->size) return -1;
        for (unsigned i = 0; i < count; ++i) {
            struct fs_dirent *e = &names[i];
            if (!e->name[0]) continue;
            int nul = 0;
            for (unsigned k = 0; k < sizeof(e->name); ++k) {
                if (e->name[k] == '\0') { nul = 1; break; }
            }
            if (!nul || !name_valid(e->name) ||
                e->ino >= FS_MAX_INODES || bit_test(scan.inuse, e->ino) ||
                scan.inodes[e->ino].parent != ino || tail == FS_MAX_INODES ||
                (ino == 0 && strcmp(e->name, "dev") == 0)) {
                return -1;
            }
            for (unsigned j = 0; j < i; ++j) {
                if (strncmp(e->name, names[j].name, sizeof(e->name)) == 0) return -1;
            }
            bit_set(scan.inuse, e->ino);
            scan.queue[tail++] = (uint8_t)e->ino;
        }
    }
    return 0;
}

static int reconcile(uint32_t block, const uint8_t *desired)
{
    struct buf *b = bread(block);
    if (!b) return -1;
    int ret = 0;
    if (memcmp(b->data, desired, BLOCK_SIZE) != 0) {
        memcpy(b->data, desired, BLOCK_SIZE);
        ret = bwrite(b);
    }
    brelse(b);
    return ret;
}

int fs_sync(void)
{
    return block_flush(bio_device()) == BLOCK_OK ? 0 : OS_EIO;
}

int fs_mount(void)
{
    struct buf *b = bread(SUPER_BLOCK);
    if (!b) return OS_EIO;
    struct fs_super on_disk;
    memcpy(&on_disk, b->data, sizeof(on_disk));
    brelse(b);
    if (on_disk.magic != FS_MAGIC || on_disk.version != FS_VERSION ||
        on_disk.nblocks <= DATA_START_BLOCK || on_disk.nblocks > BLOCK_SIZE * 8u + DATA_START_BLOCK ||
        on_disk.nblocks > block_capacity(bio_device()) || on_disk.ninodes != FS_MAX_INODES ||
        on_disk.inode_bitmap != INODE_BITMAP_BLOCK || on_disk.data_bitmap != DATA_BITMAP_BLOCK ||
        on_disk.inode_start != INODE_TABLE_BLOCK || on_disk.data_start != DATA_START_BLOCK) {
        return OS_EINVAL;
    }
    super = on_disk;
    memset(&scan, 0, sizeof(scan));
    b = bread(INODE_TABLE_BLOCK);
    if (!b) return OS_EIO;
    memcpy(scan.inodes, b->data, sizeof(scan.inodes));
    brelse(b);
    if (valid_tree() != 0) return OS_EIO;

    /* Unlinked-but-open files cannot have live handles across reboot. Clear
     * inaccessible inodes first; rebuild allocation maps from reachable data. */
    struct fs_inode empty;
    memset(&empty, 0, sizeof(empty));
    unsigned reclaimed = 0;
    for (unsigned i = 1; i < FS_MAX_INODES; ++i) {
        if (!bit_test(scan.inuse, i) && scan.inodes[i].type) {
            if (inode_write(i, &empty) != 0) return OS_EIO;
            ++reclaimed;
        }
    }
    if (reconcile(INODE_BITMAP_BLOCK, scan.inuse) != 0 ||
        reconcile(DATA_BITMAP_BLOCK, scan.data) != 0 ||
        fs_sync() != 0) {
        return OS_EIO;
    }
    memset(files, 0, sizeof(files));
    kprintf("[fs] mounted existing OSFS v2; reclaimed unreachable inodes=%u\n", reclaimed);
    return 0;
}

void fs_selftest(void)
{
    char buf[128];
    int ino = fs_lookup("/motd");
    int n;

    if (ino < 0) {
        kprintf("[fs] /motd missing\n");
        return;
    }
    n = fs_read(ino, 0, buf, sizeof(buf) - 1);
    buf[n > 0 ? n : 0] = '\0';
    kprintf("[fs] /motd: %s", buf);

    ino = fs_create("/tmp/note", 1);
    if (ino >= 0 && fs_write(ino, 0, "hello", 5) == 5) {
        char tmp[8] = {0};
        fs_read(ino, 0, tmp, 5);
        kprintf("[fs] rw test: %s\n", tmp);
    }
}

struct file *fs_file_alloc(void)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used == 0) {
            memset(&files[i], 0, sizeof(files[i]));
            files[i].used = 1;
            files[i].refs = 1;
            return &files[i];
        }
    }
    return 0;
}

struct file *fs_file_at(int index)
{
    if (index < 0 || index >= FS_MAX_FILES) {
        return 0;
    }
    return &files[index];
}

int fs_file_index(struct file *f)
{
    return (int)(f - files);
}

void fs_file_dup(struct file *f)
{
    if (f != 0 && f->used != 0) {
        f->refs++;
    }
}

int fs_chmod(int ino, unsigned mode)
{
    struct fs_inode in;
    if ((mode & ~0777u) != 0 || fs_node(ino, &in) != 0) {
        return OS_EINVAL;
    }
    in.mode = (uint16_t)mode;
    return inode_write((uint32_t)ino, &in) == 0 ? 0 : OS_EIO;
}

int fs_inode_open(int ino)
{
    for (unsigned i = 0; i < FS_MAX_FILES; ++i) {
        if (files[i].used && !files[i].pipe && !files[i].devfs && files[i].ino == ino) {
            return 1;
        }
    }
    return 0;
}

void fs_file_free(struct file *f)
{
    if (f == 0 || f->used == 0) {
        return;
    }
    if (--f->refs <= 0) {
        f->used = 0;
        f->refs = 0;
        if (f->pipe) {
            pipe_close(f->pipe, f->pipe_write_end);
        } else if (!f->devfs && !fs_inode_open(f->ino)) {
            fs_reclaim_unlinked(f->ino);
        }
    }
}
