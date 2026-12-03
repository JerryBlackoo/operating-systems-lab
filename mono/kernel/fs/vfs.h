#ifndef MONO_VFS_H
#define MONO_VFS_H

#include "fs/fs.h"
#include "shared/abi/syscall.h"

#define VFS_PATH_MAX 128
#define VFS_MAX_FD 8
#define FD_UNUSED (-1)
#define FD_CLOSED_STDIO (-2)

struct mount;
struct vpath { const struct mount *mnt; int ino; };
struct fdtable { int slots[VFS_MAX_FD]; };

struct vpath vfs_root(void);
int vfs_lookup(struct vpath cwd, const char *path, struct vpath *result);
int vfs_stat(struct vpath path, struct os_stat *st);
int vfs_open(struct vpath cwd, const char *path, unsigned flags, struct file *f);
int vfs_mkdir(struct vpath cwd, const char *path);
int vfs_unlink(struct vpath cwd, const char *path, int directory);
int vfs_rename(struct vpath cwd, const char *from, const char *to);
int vfs_readdir(struct file *f, struct os_dirent *out);
int vfs_chmod(struct vpath cwd, const char *name, unsigned mode);
int vfs_path_equal(struct vpath a, struct vpath b);

#endif
