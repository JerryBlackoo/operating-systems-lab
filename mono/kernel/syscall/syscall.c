#include "syscall/syscall.h"
#if defined(MONO_FPGA_DMA_MOCK) || defined(MONO_FPGA_DMA_ZYNQ)
#include "drivers/fpga/axi_dma.h"
#endif

#include "console.h"
#include "dev/device.h"
#include "fs/fs.h"
#include "ipc/pipe.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "mm/trap_vm.h"
#include "mm/vm.h"
#include "mm/address_space.h"
#include "mm/elf.h"
#include "mm/uaccess.h"
#include "proc/proc.h"
#include "proc/user.h"
#include "shared/abi/syscall.h"
#include "trace/trace.h"

#define COPY_CHUNK 128

/* 控制台读等待队列：UART 没有 RX 中断，由定时器 tick 轮询到数据后唤醒。
 * 读进程因此进入 SLEEPING，idle 可以在 wfi 中等待，而不是 100% 空转。 */
static struct proc *console_waiters[MAX_PROCS];
static int console_nwait;
/* 上一行由 '\r' 结束时置位：CRLF 终端紧随的 '\n' 属于同一行尾，
 * 下一次 read 直接丢弃，避免被当成一条空命令。 */
static int console_skip_lf;

static int console_waiter_add(struct proc *p)
{
    for (int i = 0; i < console_nwait; i++) {
        if (console_waiters[i] == p) {
            return 1;
        }
    }
    if (console_nwait >= MAX_PROCS) {
        return 0;
    }
    console_waiters[console_nwait++] = p;
    return 1;
}

static void console_waiter_remove(struct proc *p)
{
    for (int i = 0; i < console_nwait; i++) {
        if (console_waiters[i] != p) {
            continue;
        }
        for (int j = i + 1; j < console_nwait; j++) {
            console_waiters[j - 1] = console_waiters[j];
        }
        console_nwait--;
        return;
    }
}

void console_input_poll(void)
{
    if (console_nwait == 0 || console_rx_ready() == 0) {
        return;
    }
    for (int i = 0; i < console_nwait; i++) {
        struct proc *p = console_waiters[i];

        if (p != 0 && p->state == PROC_SLEEPING) {
            sched_make_ready(p);
        }
    }
    console_nwait = 0;
}

static int64_t sys_fork(void)
{
    uint64_t started = trace_now();
    struct proc *child = proc_fork();
    trace_end(TRACE_FORK, started, child ? child->mm->fork_shared_pages : 0);

    if (child == 0) {
        return OS_ENOMEM;
    }
    return child->pid;
}

static int64_t sys_exec(uint64_t uva, uint64_t vec)
{
    char name[VFS_PATH_MAX];
    if (copy_string_from_user(current->pagetable, name, uva, sizeof(name)) != 0) {
        return OS_EFAULT;
    }
    if (!vec) return user_exec_current(name);
    char values[EXEC_ARG_MAX][EXEC_ARG_BYTES];
    const char *args[EXEC_ARG_MAX];
    for (unsigned i = 0; i <= EXEC_ARG_MAX; ++i) {
        uintptr_t src;
        if (!user_range_valid(vec, (i + 1) * sizeof(src)) ||
            copy_from_user(current->pagetable, &src, vec + i * sizeof(src), sizeof(src)) != 0) {
            return OS_EFAULT;
        }
        if (!src) return user_exec_args(name, i, args);
        if (i == EXEC_ARG_MAX) return OS_EINVAL;
        if (copy_string_from_user(current->pagetable, values[i], src, sizeof(values[i])) != 0) {
            return OS_EFAULT;
        }
        args[i] = values[i];
    }
    return OS_EINVAL;
}

static int64_t sys_sbrk(int64_t delta)
{
    if (!current->mm) {
        return OS_EINVAL;
    }
    uint64_t old = current->mm->areas[MM_HEAP].end;
    uint64_t limit = USER_HEAP_LIMIT;
    uint64_t new_top = old;

    if (old < USER_HEAP_BASE || old > limit) {
        return OS_ENOMEM;
    }
    if (delta > 0) {
        if ((uint64_t)delta > limit - old) {
            return OS_ENOMEM;
        }
        new_top = old + (uint64_t)delta;
    } else if (delta < 0) {
        /* 先转成正的跨度，避免 INT64_MIN 取反溢出。 */
        uint64_t drop = (uint64_t)(-(delta + 1)) + 1;

        if (drop > old - USER_HEAP_BASE) {
            return OS_EINVAL;
        }
        new_top = old - drop;
    }
    if (mm_resize_heap(current, new_top) != 0) {
        return OS_ENOMEM;
    }
    return (int64_t)old;
}

static struct file *fd_file(uint64_t fd)
{
    if (fd >= VFS_MAX_FD || current->fds.slots[fd] <= 0) {
        return 0;
    }
    int index = current->fds.slots[fd] - 1;
    if (index < 0 || index >= FS_MAX_FILES) {
        return 0;
    }
    /* fs.c 的 files[] 是静态的；通过 fs_file_alloc 的返回值无法直接索引，
     * 这里用一个访问器替代。 */
    return fs_file_at(index);
}

static int next_fd(void)
{
    for (int fd = 3; fd < VFS_MAX_FD; ++fd) {
        if (current->fds.slots[fd] <= 0) return fd;
    }
    return OS_EBADF;
}

static int64_t sys_open(uint64_t uva_path, uint64_t flags)
{
    char path[VFS_PATH_MAX];
    if (copy_string_from_user(current->pagetable, path, uva_path, sizeof(path)) != 0) {
        return OS_EFAULT;
    }
    if ((flags & ~((uint64_t)(3u | OS_O_CREATE | OS_O_TRUNC))) || (flags & 3u) == 3u) {
        return OS_EINVAL;
    }
    if ((flags & OS_O_TRUNC) && (flags & 3u) == OS_O_RDONLY) {
        return OS_EPERM;
    }
    int fd = next_fd();
    if (fd < 0) return fd;
    struct file *f = fs_file_alloc();
    if (!f) return OS_ENOMEM;
    int err = vfs_open(current->cwd, path, (unsigned)flags, f);
    if (err < 0) {
        fs_file_free(f);
        return err;
    }
    current->fds.slots[fd] = fs_file_index(f) + 1;
    return fd;
}

static int64_t sys_close(uint64_t fd)
{
    if (fd >= VFS_MAX_FD) return OS_EBADF;
    struct file *f = fd_file(fd);
    if (!f && (fd >= 3 || current->fds.slots[fd] == FD_CLOSED_STDIO)) return OS_EBADF;
    current->fds.slots[fd] = fd < 3 ? FD_CLOSED_STDIO : FD_UNUSED;
    if (f) fs_file_free(f);
    return 0;
}

static int64_t sys_write(uint64_t fd, uint64_t uva, uint64_t len)
{
    char buffer[COPY_CHUNK];
    uint64_t done = 0;

    if (!user_range_valid(uva, len)) {
        return OS_EFAULT;
    }
    struct file *f = fd_file(fd);
    if (fd >= 3 || f) {
        if (f == 0) {
            return OS_EBADF;
        }
        /* 按 open 模式拒绝写只读 fd（stdio 的 0/1/2 不经过这里）。 */
        if ((f->flags & 3) != OS_O_WRONLY && (f->flags & 3) != OS_O_RDWR) {
            return OS_EBADF;
        }
        if (f->pipe) {
            while (done < len) {
                uint64_t n = len - done;
                if (n > sizeof(buffer)) n = sizeof(buffer);
                if (copy_from_user(current->pagetable, buffer, uva + done, n) != 0)
                    return done ? (int64_t)done : OS_EFAULT;
                int wrote = pipe_write(f->pipe, buffer, (uint32_t)n);
                if (wrote <= 0) return done ? (int64_t)done : wrote;
                done += (uint64_t)wrote;
                if ((uint64_t)wrote < n) return (int64_t)done;
            }
            return (int64_t)done;
        }
        if (f->dev != 0) {
            /* 设备文件统一走 devsw；先拷入内核缓冲，再交给驱动。 */
            if (f->dev < 0 || f->dev >= device_count ||
                devices[f->dev].write == 0) {
                return OS_EIO;
            }
            uint64_t n = len;
            int wrote;

            if (n == 0) {
                return 0;
            }
            if (n > sizeof(buffer)) {
                n = sizeof(buffer);
            }
            if (copy_from_user(current->pagetable, buffer, uva, n) != 0) {
                return OS_EFAULT;
            }
            wrote = devices[f->dev].write(buffer, (uint32_t)n);
            if (wrote <= 0) {
                return OS_EIO;
            }
            return wrote;
        }
        /* 目录的数据块是文件系统元数据；按普通文件写入会伪造目录项。 */
        if (f->devfs || fs_is_dir(f->ino) != 0) {
            return OS_EINVAL;
        }
        while (done < len) {
            uint64_t n = len - done;
            if (n > sizeof(buffer)) {
                n = sizeof(buffer);
            }
            if (copy_from_user(current->pagetable, buffer, uva + done, n) != 0) {
                /* 已写入的部分要如实返回，调用方才能续写剩余数据。 */
                return done > 0 ? (int64_t)done : OS_EFAULT;
            }
            int wrote = fs_write(f->ino, f->off, buffer, (uint32_t)n);
            if (wrote <= 0) {
                return done > 0 ? (int64_t)done : OS_EIO;
            }
            f->off += (uint32_t)wrote;
            done += (uint64_t)wrote;
            if (wrote != (int)n) {
                /* 短写：返回已写入字节数；报错会让调用方在已前进的偏移上重试。 */
                return (int64_t)done;
            }
        }
        return (int64_t)len;
    }

    if ((fd != 1 && fd != 2) || current->fds.slots[fd] == FD_CLOSED_STDIO) {
        return OS_EBADF;
    }
    while (done < len) {
        uint64_t n = len - done;
        if (n > sizeof(buffer)) {
            n = sizeof(buffer);
        }
        if (copy_from_user(current->pagetable, buffer, uva + done, n) != 0) {
            return done > 0 ? (int64_t)done : OS_EFAULT;
        }
        for (uint64_t i = 0; i < n; i++) {
            if (buffer[i] == '\n') {
                console_putchar('\r');
            }
            console_putchar(buffer[i]);
        }
        done += n;
    }
    return (int64_t)len;
}

static int64_t sys_read(uint64_t fd, uint64_t uva, uint64_t len)
{
    char buffer[COPY_CHUNK];
    uint64_t n = 0;

    if (!user_range_valid(uva, len)) {
        return OS_EFAULT;
    }
    struct file *f = fd_file(fd);
    if (fd >= 3 || f) {
        if (f == 0) {
            return OS_EBADF;
        }
        /* 按 open 模式拒绝读只写 fd。 */
        if ((f->flags & 3) != OS_O_RDONLY && (f->flags & 3) != OS_O_RDWR) {
            return OS_EBADF;
        }
        if (f->pipe) {
            uint64_t cap = len < sizeof(buffer) ? len : sizeof(buffer);
            if (vm_check_access(current->pagetable, uva, cap, VM_WRITE) != 0) return OS_EFAULT;
            int got = pipe_read(f->pipe, buffer, (uint32_t)cap);
            if (got > 0 && copy_to_user(current->pagetable, uva, buffer, (uint64_t)got) != 0)
                return OS_EFAULT;
            return got;
        }
        if (f->dev != 0) {
            uint64_t n = len;
            int got;

            if (f->dev < 0 || f->dev >= device_count ||
                devices[f->dev].read == 0) {
                return OS_EIO;
            }
            if (n == 0) {
                return 0;
            }
            if (n > sizeof(buffer)) {
                n = sizeof(buffer);
            }
            if (vm_check_access(current->pagetable, uva, n, VM_WRITE) != 0) {
                return OS_EFAULT;
            }
            got = devices[f->dev].read(buffer, (uint32_t)n);
            if (got < 0) {
                return OS_EIO;
            }
            if (got == 0) {
                return 0;
            }
            if ((uint64_t)got > n) {
                return OS_EIO;
            }
            if (copy_to_user(current->pagetable, uva, buffer, (uint64_t)got) != 0) {
                return OS_EFAULT;
            }
            return got;
        }
        /* 目录数据是文件系统元数据；按普通文件读取只会把 dirent 原始字节
         * 泄露给用户，和 write 路径一样直接拒绝。 */
        if (f->devfs || fs_is_dir(f->ino) != 0) {
            return OS_EINVAL;
        }
        if (len > sizeof(buffer)) {
            len = sizeof(buffer);
        }
        int got = fs_read(f->ino, f->off, buffer, (uint32_t)len);
        if (got < 0) {
            return OS_EIO;
        }
        if (got == 0) {
            return 0;
        }
        /* 先确认整段数据已送达用户空间，再推进偏移；否则拷贝失败会
         * 丢掉这一段文件内容。 */
        if (copy_to_user(current->pagetable, uva, buffer, (uint64_t)got) != 0) {
            return OS_EFAULT;
        }
        f->off += (uint32_t)got;
        return got;
    }

    if (fd != 0 || current->fds.slots[0] == FD_CLOSED_STDIO) {
        return OS_EBADF;
    }
    /* 一次 read 必须吃掉整行：缓冲区满后继续消费到换行，只做截断，
     * 否则剩余字符会被下一次 read 当成一条新命令执行。 */
    uint64_t cap = len < sizeof(buffer) ? len : sizeof(buffer);

    if (vm_check_access(current->pagetable, uva, cap, VM_WRITE) != 0) {
        return OS_EFAULT;
    }

    while (cap > 0) {
        int c;

        /* 控制台按行缓冲：无字符时睡眠，由定时器 tick 轮询 UART 后
         * 唤醒；避免 yield 后立即被选回造成空转。 */
        while (console_rx_ready() == 0) {
            if (console_waiter_add(current) == 0) {
                /* 等待队列异常满：退回让出 CPU，避免永久睡死。 */
                yield();
                continue;
            }
            current->state = PROC_SLEEPING;
            sched();
            console_waiter_remove(current);
        }
        c = console_try_getchar();
        if (c < 0) {
            /* 与 tick 唤醒竞争：字符可能已被其他读者取走，重新等待。 */
            continue;
        }
        if (c == '\r') {
            console_skip_lf = 1;
            c = '\n';
        } else if (c == '\n') {
            if (console_skip_lf != 0) {
                /* 丢弃上一行 CRLF 的 LF，继续等待下一条命令行。 */
                console_skip_lf = 0;
                continue;
            }
        } else if (console_skip_lf != 0) {
            /* 不是 LF：说明是 CR-only 终端，恢复普通字符处理。 */
            console_skip_lf = 0;
        }
        if (c == '\n') {
            console_putchar('\r');
            console_putchar('\n');
            if (n < cap) {
                buffer[n++] = '\n';
            }
            break;
        }
        if (c == 8 || c == 127) {
            if (n > 0) {
                n--;
                console_write("\b \b");
            }
            continue;
        }
        if (n < cap) {
            console_putchar((char)c);
            buffer[n++] = (char)c;
        }
    }
    if (n == 0) {
        return 0;
    }
    if (copy_to_user(current->pagetable, uva, buffer, n) != 0) {
        return OS_EFAULT;
    }
    return (int64_t)n;
}

static int64_t sys_dup(uint64_t old)
{
    struct file *f = fd_file(old);
    if (!f) return OS_EBADF;
    int new = next_fd();
    if (new < 0) return new;
    fs_file_dup(f);
    current->fds.slots[new] = current->fds.slots[old];
    return new;
}

static int64_t sys_dup2(uint64_t from, uint64_t to)
{
    if (to >= VFS_MAX_FD) return OS_EBADF;
    struct file *f = fd_file(from);
    if (!f) return OS_EBADF; /* only installed file/pipe objects can be duplicated */
    if (from == to) return (int64_t)to;
    fs_file_dup(f);
    (void)sys_close(to);
    current->fds.slots[to] = fs_file_index(f) + 1;
    return (int64_t)to;
}

static int64_t sys_pipe(uint64_t uva)
{
    int32_t ends[2];
    if (vm_check_access(current->pagetable, uva, sizeof(ends), VM_WRITE) != 0) return OS_EFAULT;
    ends[0] = next_fd();
    if (ends[0] < 0) return OS_EBADF;
    struct file *reader = fs_file_alloc(), *writer = fs_file_alloc();
    if (!reader || !writer) {
        fs_file_free(reader); fs_file_free(writer);
        return OS_ENOMEM;
    }
    current->fds.slots[ends[0]] = fs_file_index(reader) + 1;
    ends[1] = next_fd();
    if (ends[1] < 0) {
        (void)sys_close(ends[0]); fs_file_free(writer);
        return OS_EBADF;
    }
    struct pipe *p = pipe_create();
    if (!p) {
        (void)sys_close(ends[0]); fs_file_free(writer);
        return OS_ENOMEM;
    }
    reader->pipe = writer->pipe = p;
    reader->flags = OS_O_RDONLY;
    writer->flags = OS_O_WRONLY;
    writer->pipe_write_end = 1;
    current->fds.slots[ends[1]] = fs_file_index(writer) + 1;
    if (copy_to_user(current->pagetable, uva, ends, sizeof(ends)) != 0) {
        (void)sys_close(ends[0]); (void)sys_close(ends[1]);
        return OS_EFAULT;
    }
    return 0;
}

static int64_t sys_lseek(uint64_t fd, int64_t offset, uint64_t how)
{
    struct file *f = fd_file(fd);
    if (!f) return OS_EBADF;
    struct fs_inode in;
    if (f->pipe || f->devfs || fs_node(f->ino, &in) != 0 || in.type != OS_FT_REG) return OS_EINVAL;
    int64_t base;
    switch (how) {
    case OS_SEEK_SET: base = 0; break;
    case OS_SEEK_CUR: base = f->off; break;
    case OS_SEEK_END: base = in.size; break;
    default: return OS_EINVAL;
    }
    if (offset < -base || offset > (int64_t)UINT32_MAX - base) return OS_EINVAL;
    f->off = (uint32_t)(base + offset);
    return f->off;
}

static int64_t sys_getdents(uint64_t fd, uint64_t uva, uint64_t len)
{
    struct file *f = fd_file(fd);
    if (!f) return OS_EBADF;
    if (len < sizeof(struct os_dirent) || !user_range_valid(uva, len)) return OS_EINVAL;
    uint64_t done = 0;
    while (len - done >= sizeof(struct os_dirent)) {
        struct os_dirent entry;
        int ret = vfs_readdir(f, &entry);
        if (ret <= 0) return done ? (int64_t)done : ret;
        if (copy_to_user(current->pagetable, uva + done, &entry, sizeof(entry)) != 0) {
            return done ? (int64_t)done : OS_EFAULT;
        }
        ++f->off;
        done += sizeof(entry);
    }
    return (int64_t)done;
}

static int64_t sys_path(uint64_t nr, uint64_t uva, uint64_t arg)
{
    char path[VFS_PATH_MAX];
    if (copy_string_from_user(current->pagetable, path, uva, sizeof(path)) != 0) {
        return OS_EFAULT;
    }
    struct vpath cwd = current->cwd;
    if (nr == OS_SYS_MKDIR) return vfs_mkdir(cwd, path);
    if (nr == OS_SYS_UNLINK || nr == OS_SYS_RMDIR) return vfs_unlink(cwd, path, nr == OS_SYS_RMDIR);
    if (nr == OS_SYS_CHMOD) return arg <= 0777 ? vfs_chmod(cwd, path, (unsigned)arg) : OS_EINVAL;
    if (nr == OS_SYS_RENAME) {
        char dest[VFS_PATH_MAX];
        if (copy_string_from_user(current->pagetable, dest, arg, sizeof(dest)) != 0) return OS_EFAULT;
        return vfs_rename(cwd, path, dest);
    }
    struct vpath target;
    struct os_stat st;
    int ret = vfs_lookup(cwd, path, &target);
    if (ret < 0) return ret;
    ret = vfs_stat(target, &st);
    if (ret < 0) return ret;
    if (nr == OS_SYS_CHDIR) {
        if (st.type != OS_FT_DIR || !(st.mode & 0100)) return OS_EPERM;
        current->cwd = target;
        return 0;
    }
    return copy_to_user(current->pagetable, arg, &st, sizeof(st)) == 0 ? 0 : OS_EFAULT;
}

#ifdef PLATFORM_ZYNQ
/* ARM SVC 入口用 32 位寄存器传参；转成公共 64 位 ABI。 */
int64_t arm_syscall_dispatch(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2)
{
    if (nr == OS_SYS_SBRK || nr == OS_SYS_WAITPID) {
        /* sbrk 的增量和 waitpid 选择器都是有符号 32 位。 */
        return syscall_dispatch(nr, (uint64_t)(int64_t)(int32_t)a0, a1, a2);
    }
    if (nr == OS_SYS_LSEEK) return syscall_dispatch(nr, a0, (uint64_t)(int64_t)(int32_t)a1, a2);
    return syscall_dispatch(nr, a0, a1, a2);
}
#endif

void proc_exit_cleanup(void)
{
    struct mm_struct *old = current->mm;

    console_waiter_remove(current);
#if defined(MONO_FPGA_DMA_MOCK) || defined(MONO_FPGA_DMA_ZYNQ)
    fpga_dma_discard(current->pid);
#endif

    /* 归还该进程占用的文件表槽位，避免退出时泄漏。 */
    for (int fd = 0; fd < VFS_MAX_FD; fd++) {
        if (current->fds.slots[fd] > 0) {
            struct file *f = fd_file((uint64_t)fd);
            if (f != 0) {
                fs_file_free(f);
            }
            current->fds.slots[fd] = -1;
        }
    }
    vm_swap_release(current);
    if (old) {
        vm_switch(vm_kernel_pagetable());
        mm_switch_proc(current, 0);
        mm_destroy(old);
    }
}

static int64_t dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2)
{
    switch (nr) {
    case OS_SYS_NOP:
        return 0;
    case OS_SYS_WRITE:
        return sys_write(a0, a1, a2);
    case OS_SYS_READ:
        return sys_read(a0, a1, a2);
    case OS_SYS_EXIT:
        proc_terminate((int)a0);
#ifdef MONO_VERIFY
    case OS_SYS_VERIFY_IRQ_PREEMPTIONS:
        return current->irq_preemptions;
#endif
    case OS_SYS_SLEEP:
        return sched_sleep(a0) == 0 ? 0 : OS_EINVAL;
    case OS_SYS_WAITPID:
        return proc_wait((int64_t)a0, a1, a2);
#ifdef MONO_TRACE
    case OS_SYS_TRACE:
        trace_report(a0 != 0);
        return 0;
    case OS_SYS_FREEPAGES:
        return (int64_t)pmm_free_page_count();
#endif
    case OS_SYS_FORK:
        return sys_fork();
    case OS_SYS_EXEC:
        return sys_exec(a0, a1);
    case OS_SYS_SBRK:
        return sys_sbrk((int64_t)a0);
    case OS_SYS_OPEN:
        return sys_open(a0, a1);
    case OS_SYS_CLOSE:
        return sys_close(a0);
    case OS_SYS_MKDIR: case OS_SYS_STAT: case OS_SYS_CHDIR: case OS_SYS_CHMOD:
    case OS_SYS_UNLINK: case OS_SYS_RMDIR: case OS_SYS_RENAME:
        return sys_path(nr, a0, a1);
    case OS_SYS_PIPE:
        return sys_pipe(a0);
    case OS_SYS_DUP2:
        return sys_dup2(a0, a1);
    case OS_SYS_DUP:
        return sys_dup(a0);
    case OS_SYS_SYNC:
        return fs_sync();
    case OS_SYS_LSEEK:
        return sys_lseek(a0, (int64_t)a1, a2);
    case OS_SYS_GETDENTS:
        return sys_getdents(a0, a1, a2);
    case OS_SYS_GETPID:
        return current->pid;
    case OS_SYS_YIELD:
        yield();
        return 0;
    case OS_SYS_PS:
        proc_dump();
        return 0;
    default:
        kprintf("[syscall] bad nr=%d\n", (int)nr);
        return OS_ENOSYS;
    }
}


int64_t syscall_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2)
{
    uint64_t started = trace_now();
    int64_t rc = dispatch(nr, a0, a1, a2);
    trace_end(TRACE_SYSCALL, started, nr);
    return rc;
}
