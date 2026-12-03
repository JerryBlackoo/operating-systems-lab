#include "fs/vfs.h"

#include <stddef.h>
#include "dev/device.h"
#include "lib/string.h"
#include "proc/proc.h"

struct super_block { const char *name; };
struct mount {
    const struct super_block *sb;
    struct vpath parent;
    int root;
};

/* Single cached root mount and one virtual root mount for devices.
 * No per-process mount namespaces; attach additional filesystem instances
 * here after OSFS state is no longer single-instance. */
static const struct super_block osfs_sb = {"osfs"};
static const struct super_block devfs_sb = {"devfs"};
static const struct mount root_mount = {&osfs_sb, {0, 0}, 0};
static const struct mount dev_mount = {&devfs_sb, {&root_mount, 0}, 0};

struct vpath vfs_root(void)
{
    return (struct vpath){&root_mount, 0};
}

int vfs_path_equal(struct vpath a, struct vpath b)
{
    return a.mnt == b.mnt && a.ino == b.ino;
}

int vfs_stat(struct vpath p, struct os_stat *st)
{
    if (p.mnt == &dev_mount) {
        if (p.ino < 0 || p.ino >= device_count) {
            return OS_ENOENT;
        }
        *st = (struct os_stat){p.ino ? OS_FT_DEV : OS_FT_DIR, 0, p.ino ? 0666 : 0555};
    } else {
        struct fs_inode in;
        if (fs_node(p.ino, &in) != 0) {
            return OS_ENOENT;
        }
        *st = (struct os_stat){in.type, in.size, in.mode};
    }
    return 0;
}

static int step(struct vpath *p, const char *component)
{
    struct os_stat st;
    if (vfs_stat(*p, &st) < 0 || st.type != OS_FT_DIR) {
        return OS_ENOENT;
    }
    if (!(st.mode & 0100)) {
        return OS_EPERM;
    }
    if (strcmp(component, ".") == 0) {
        return 0;
    }
    if (strcmp(component, "..") == 0) {
        if (p->ino == p->mnt->root) {
            if (p->mnt->parent.mnt) {
                *p = p->mnt->parent;
            }
        } else {
            struct fs_inode in;
            if (fs_node(p->ino, &in) != 0) {
                return OS_ENOENT;
            }
            p->ino = in.parent;
        }
    } else if (p->mnt == &dev_mount) {
        p->ino = dev_lookup(component);
        if (p->ino <= 0) {
            return OS_ENOENT;
        }
    } else if (p->ino == 0 && strcmp(component, "dev") == 0) {
        *p = (struct vpath){&dev_mount, 0};
    } else {
        p->ino = fs_lookup_at(p->ino, component);
        if (p->ino < 0) {
            return OS_ENOENT;
        }
    }
    return 0;
}

int vfs_lookup(struct vpath cwd, const char *path, struct vpath *out)
{
    if (!path || !*path) {
        return OS_ENOENT;
    }
    struct vpath p = path[0] == '/' || !cwd.mnt ? vfs_root() : cwd;
    while (*path) {
        while (*path == '/') ++path;
        if (!*path) {
            struct os_stat st;
            if (vfs_stat(p, &st) < 0 || st.type != OS_FT_DIR) {
                return OS_ENOENT;
            }
            break;
        }
        char component[28];
        unsigned n = 0;
        while (*path && *path != '/') {
            if (n == sizeof(component) - 1) return OS_EINVAL;
            component[n++] = *path++;
        }
        component[n] = '\0';
        int ret = step(&p, component);
        if (ret < 0) return ret;
    }
    *out = p;
    return 0;
}

static int parent_path(struct vpath cwd, const char *path, struct vpath *p, char *name)
{
    size_t len = strlen(path);
    if (!len || len >= VFS_PATH_MAX) return OS_EINVAL;
    while (len && path[len - 1] == '/') --len;
    if (!len) return OS_EPERM;
    size_t from = len;
    while (from && path[from - 1] != '/') --from;
    if (len - from >= 28) return OS_EINVAL;
    memcpy(name, path + from, len - from);
    name[len - from] = '\0';
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return OS_EINVAL;
    *p = cwd.mnt ? cwd : vfs_root();
    if (from) {
        char parent[VFS_PATH_MAX];
        memcpy(parent, path, from);
        parent[from] = '\0';
        int ret = vfs_lookup(cwd, parent, p);
        if (ret < 0) return ret;
    }
    struct os_stat st;
    if (vfs_stat(*p, &st) < 0 || st.type != OS_FT_DIR) return OS_ENOENT;
    if (p->mnt != &root_mount || !(st.mode & 0200) || !(st.mode & 0100) ||
        (p->ino == 0 && strcmp(name, "dev") == 0)) return OS_EPERM;
    return 0;
}

int vfs_open(struct vpath cwd, const char *name, unsigned flags, struct file *f)
{
    struct vpath p;
    int ret = vfs_lookup(cwd, name, &p);
    if (ret == OS_ENOENT && (flags & OS_O_CREATE)) {
        char leaf[28];
        size_t len = strlen(name);
        if (!len || name[len - 1] == '/') return OS_EINVAL;
        ret = parent_path(cwd, name, &p, leaf);
        if (ret < 0) return ret;
        p.ino = fs_create_at(p.ino, leaf, 1, 0644);
        if (p.ino < 0) return OS_EIO;
    } else if (ret < 0) return ret;

    struct os_stat st;
    if (vfs_stat(p, &st) < 0) return OS_ENOENT;
    unsigned access = flags & 3u;
    if (((access == OS_O_RDONLY || access == OS_O_RDWR) && !(st.mode & 0400)) ||
        ((access == OS_O_WRONLY || access == OS_O_RDWR) && !(st.mode & 0200)) ||
        (st.type == OS_FT_DIR && (access != OS_O_RDONLY || (flags & OS_O_TRUNC)))) {
        return OS_EPERM;
    }
    if ((flags & OS_O_TRUNC) && st.type == OS_FT_REG && fs_truncate(p.ino) != 0) {
        return OS_EIO;
    }
    f->ino = p.ino;
    f->dev = st.type == OS_FT_DEV ? p.ino : 0;
    f->devfs = p.mnt == &dev_mount;
    f->flags = (int)flags;
    return 0;
}

int vfs_mkdir(struct vpath cwd, const char *path)
{
    struct vpath p;
    char name[28];
    int ret = parent_path(cwd, path, &p, name);
    if (ret < 0) return ret;
    if (fs_lookup_at(p.ino, name) >= 0) return OS_EEXIST;
    return fs_create_at(p.ino, name, 2, 0755) < 0 ? OS_EIO : 0;
}

int vfs_unlink(struct vpath cwd, const char *path, int directory)
{
    struct vpath parent, target;
    char name[28];
    int ret = vfs_lookup(cwd, path, &target);
    if (ret < 0) return ret;
    ret = parent_path(cwd, path, &parent, name);
    if (ret < 0) return ret;
    if (directory) {
        for (int i = 0; i < MAX_PROCS; ++i) {
            struct proc *p = proc_at(i);
            if (p->state != PROC_UNUSED && vfs_path_equal(p->cwd, target)) return OS_EBUSY;
        }
        if (fs_inode_open(target.ino)) return OS_EBUSY;
    }
    int ino = fs_unlink_at(parent.ino, name, directory);
    if (ino < 0) return ino;
    if (!fs_inode_open(ino)) fs_reclaim_unlinked(ino);
    return 0;
}

int vfs_rename(struct vpath cwd, const char *from, const char *to)
{
    struct vpath a, b, source;
    char oldname[28], newname[28];
    int ret = vfs_lookup(cwd, from, &source);
    if (ret < 0) return ret;
    ret = parent_path(cwd, from, &a, oldname);
    if (ret < 0) return ret;
    ret = parent_path(cwd, to, &b, newname);
    if (ret < 0) return ret;
    return fs_rename_at(a.ino, oldname, b.ino, newname);
}

int vfs_readdir(struct file *f, struct os_dirent *out)
{
    if (f->pipe || f->dev || (!f->devfs && !fs_is_dir(f->ino))) return OS_EINVAL;
    memset(out, 0, sizeof(*out));
    if (f->devfs) {
        unsigned dev = f->off + 1;
        if (dev >= (unsigned)device_count) return 0;
        out->ino = dev;
        out->type = OS_FT_DEV;
        strncpy(out->name, devices[dev].name, sizeof(out->name) - 1);
        return 1;
    }
    if (f->ino == 0 && f->off == 0) {
        memcpy(out->name, "dev", 4);
        out->type = OS_FT_DIR;
        return 1;
    }
    uint32_t index = f->off - (f->ino == 0);
    struct fs_dirent entry;
    while (fs_readdir(f->ino, index, &entry) == 0) {
        if (entry.name[0]) {
            struct fs_inode in;
            if (fs_node((int)entry.ino, &in) != 0) return OS_EIO;
            memcpy(out->name, entry.name, sizeof(out->name) - 1);
            out->ino = entry.ino;
            out->type = in.type;
            return 1;
        }
        ++index;
        ++f->off;
    }
    return 0;
}

int vfs_chmod(struct vpath cwd, const char *name, unsigned mode)
{
    struct vpath p;
    int ret = vfs_lookup(cwd, name, &p);
    if (ret < 0) return ret;
    if (p.mnt != &root_mount) return OS_EPERM;
    return fs_chmod(p.ino, mode);
}
