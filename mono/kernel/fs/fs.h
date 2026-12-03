#ifndef KERNEL_FS_FS_H
#define KERNEL_FS_FS_H

#include <stdint.h>

#define FS_MAGIC 0x4f534c42u /* "OSLB" */
#define FS_VERSION 2u
#define FS_MAX_INODES 64
#define FS_MAX_FILES 32
#define FS_DIRECT_COUNT 8u
#define FS_MAX_FILE_SIZE ((FS_DIRECT_COUNT + 1024u) * 4096u)

struct fs_inode {
    uint16_t type;      /* 0 free, 1 file, 2 dir */
    uint16_t nlink;
    uint32_t size;
    uint32_t direct[8];
    uint16_t mode; /* single-user read/write/search bits */
    uint16_t parent;
    uint32_t indirect; /* one block of uint32_t data block indices */
};

struct fs_dirent {
    char name[28];
    uint32_t ino;
};

struct pipe;

struct file {
    int used;
    int refs;           /* fork 后父子进程共享同一个打开文件 */
    int ino;
    int devfs;
    int dev;            /* 0 = FS, 1 = null, 2 = zero */
    uint32_t off;
    int flags;
    struct pipe *pipe;
    int pipe_write_end;
};

void fs_init(void); /* explicitly format the volatile RAM root */
int fs_mount(void);
int fs_sync(void);
void fs_selftest(void);

int fs_lookup(const char *path);
int fs_create(const char *path, int type);
int fs_mkdir(const char *path);
int fs_read(int ino, uint32_t off, void *dst, uint32_t len);
int fs_write(int ino, uint32_t off, const void *src, uint32_t len);
int fs_truncate(int ino);
int fs_readdir(int ino, uint32_t index, struct fs_dirent *out);
int fs_is_dir(int ino);
int fs_chmod(int ino, unsigned mode);
int fs_inode_open(int ino);
int fs_node(int ino, struct fs_inode *out);
int fs_lookup_at(int dir, const char *name);
int fs_create_at(int parent, const char *name, int type, unsigned mode);
int fs_unlink_at(int parent, const char *name, int directory);
int fs_rename_at(int from, const char *oldname, int to, const char *newname);
void fs_reclaim_unlinked(int ino);

struct file *fs_file_alloc(void);
struct file *fs_file_at(int index);
int fs_file_index(struct file *f);
void fs_file_dup(struct file *f);
void fs_file_free(struct file *f);

#endif
