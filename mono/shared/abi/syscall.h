#ifndef SHARED_ABI_SYSCALL_H
#define SHARED_ABI_SYSCALL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 系统调用号。删除的编号保留，不复用。 */
enum {
    OS_SYS_NOP = 0x0000,
    OS_SYS_WRITE = 0x0001,
    OS_SYS_READ = 0x0002,
    OS_SYS_EXIT = 0x0003,
    OS_SYS_GETPID = 0x0004,
    OS_SYS_YIELD = 0x0005,
    OS_SYS_FORK = 0x0006,
    OS_SYS_EXEC = 0x0007,
    OS_SYS_SBRK = 0x0008,
    OS_SYS_OPEN = 0x0009,
    OS_SYS_CLOSE = 0x000a,
    OS_SYS_PS = 0x000b,
    OS_SYS_MKDIR = 0x000c,
    OS_SYS_STAT = 0x000d,
    OS_SYS_GETC = 0x000e,
    OS_SYS_PUTS = 0x000f,
    OS_SYS_WAITPID = 0x0010,
    OS_SYS_SLEEP   = 0x0011,
    OS_SYS_UNLINK = 0x0012,
    OS_SYS_RMDIR  = 0x0013,
    OS_SYS_RENAME = 0x0014,
    OS_SYS_LSEEK = 0x0015,
    OS_SYS_DUP = 0x0016,
    OS_SYS_GETDENTS = 0x0017,
    OS_SYS_CHDIR = 0x0018,
    OS_SYS_CHMOD = 0x0019,
    OS_SYS_SYNC  = 0x001a,
    OS_SYS_PIPE  = 0x001b,
    OS_SYS_DUP2  = 0x001c,
    OS_SYS_TRACE = 0x001d,
    OS_SYS_FREEPAGES = 0x001e,
    OS_SYS_VERIFY_IRQ_PREEMPTIONS = 0x7ff0,
};

/* 统一错误码：负值表示失败。 */
enum {
    OS_EPERM = -1,
    OS_ENOENT = -2,
    OS_EIO = -3,
    OS_EBADF = -4,
    OS_ENOMEM = -5,
    OS_EEXIST = -6,
    OS_EINVAL = -7,
    OS_ENOSYS = -8,
    OS_EFAULT = -9,
    OS_ECHILD = -10,
    OS_EBUSY = -11,
    OS_ENOEXEC = -12,
    OS_EPIPE = -13,
};

enum { OS_WNOHANG = 1 };

/* open 标志。 */
enum {
    OS_O_RDONLY = 0x0000,
    OS_O_WRONLY = 0x0001,
    OS_O_RDWR = 0x0002,
    OS_O_CREATE = 0x0100,
    OS_O_TRUNC = 0x0200,
};

/* 文件类型。 */
enum {
    OS_FT_REG = 1,
    OS_FT_DIR = 2,
    OS_FT_DEV = 3,
};

enum { OS_SEEK_SET, OS_SEEK_CUR, OS_SEEK_END };

struct os_stat {
    uint32_t type;
    uint32_t size;
    uint32_t mode;
};

/* /dev/fpga0: read this pair, write an exact little-endian uint32_t output. */
struct os_fpga_gpio_state {
    uint32_t value;
    uint32_t irq_events;
};

struct os_dirent {
    uint32_t ino;
    uint32_t type;
    char name[28];
};

#ifdef __cplusplus
}
#endif

#endif /* SHARED_ABI_SYSCALL_H */
