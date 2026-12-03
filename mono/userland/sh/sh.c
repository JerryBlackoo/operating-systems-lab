#include "userland/lib.h"

static void prompt(void)
{
    while (os_waitpid(-1, 0, OS_WNOHANG) > 0) {
        /* init becomes shell and adopts orphan children. Reap between commands. */
    }
    os_puts("sh> ");
}

#ifdef MONO_VERIFY
static void check_vfs(void)
{
    struct os_stat st;
    struct os_dirent entries[4];
    char buf[5] = {0};
    int valid = os_mkdir("/tmp/vfs") == 0 &&
                os_chdir("/tmp/vfs") == 0 &&
                os_rmdir("/tmp/vfs") == OS_EBUSY;
    long fd = os_open("note", OS_O_RDWR | OS_O_CREATE);
    long same = os_dup((int)fd);
    valid &= fd >= 3 && same >= 3 &&
             os_write((int)fd, "abcd", 4) == 4 &&
             os_lseek((int)same, -2, OS_SEEK_END) == 2 &&
             os_read((int)fd, buf, 2) == 2 && buf[0] == 'c' && buf[1] == 'd' &&
             os_rename("note", "../moved") == 0 &&
             os_stat("../moved", &st) == 0 && st.size == 4 && st.type == OS_FT_REG &&
             os_chmod("../moved", 0444) == 0 &&
             os_open("../moved", OS_O_WRONLY) == OS_EPERM &&
             os_unlink("../moved") == 0 && os_open("../moved", 0) == OS_ENOENT &&
             os_lseek((int)fd, 0, OS_SEEK_SET) == 0 &&
             os_read((int)same, buf, 4) == 4 && buf[0] == 'a' && buf[3] == 'd' &&
             os_close((int)fd) == 0 && os_close((int)same) == 0;
    long dev = os_open("/dev", OS_O_RDONLY);
    valid &= dev >= 3 &&
             os_getdents((int)dev, entries, sizeof(entries)) >= 2 * (long)sizeof(entries[0]) &&
             entries[0].type == OS_FT_DEV && entries[1].type == OS_FT_DEV &&
             os_close((int)dev) == 0 &&
             os_chdir("..") == 0 && os_rmdir("vfs") == 0 && os_chdir("/") == 0;
    if (!valid) {
        os_puts("[verify] VFS lifecycle FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] VFS relative paths permissions devfs and shared descriptors ok\n");
}
#endif

#ifdef MONO_VERIFY
#ifndef MONO_ROOT_VIRTIO
static void check_elf_exec(void)
{
    const char *const args[] = {"/bin/hello", "argv-test", 0};
    long fd = os_open("/tmp/invalid-elf", OS_O_WRONLY | OS_O_CREATE);
    if (fd < 0 || os_write((int)fd, "bad", 3) != 3 ||
        os_close((int)fd) != 0 || os_chmod("/tmp/invalid-elf", 0755) != 0 ||
        os_exec("/tmp/invalid-elf") != OS_ENOEXEC || os_unlink("/tmp/invalid-elf") != 0) {
        os_puts("[verify] invalid ELF handling FAILED\n");
        os_exit(1);
    }
    long pid = os_fork();
    if (pid == 0) {
        (void)os_execv(args[0], args);
        os_exit(1);
    }
    int32_t status = -1;
    if (pid < 0 || os_waitpid(pid, &status, 0) != pid || status != 29) {
        os_puts("[verify] ELF argv execution FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] ELF rejected invalid file and ran /bin/hello with argv\n");
}
#endif

static void check_syscall_buffers(void)
{
    char buf[2] = {0};
    void *bad = (void *)(uintptr_t)UINTPTR_MAX;
    long fd = os_open("/motd", OS_O_RDONLY);
    if (fd < 0 ||
        os_write(1, bad, 2) != OS_EFAULT ||
        os_write(1, buf, (unsigned long)-1) != OS_EFAULT ||
        os_mkdir(bad) != OS_EFAULT ||
        os_read((int)fd, bad, 1) != OS_EFAULT ||
        os_read((int)fd, buf, 1) != 1 || buf[0] != 'W' ||
        os_close((int)fd) != 0) {
        os_puts("[verify] syscall buffer rejection FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] syscall bad pointers rejected without consuming file data\n");

    volatile char *heap = (volatile char *)os_sbrk(8192);
    if ((long)heap < 0 || heap[0] != 0 || heap[4096] != 0) {
        os_puts("[verify] heap growth FAILED\n");
        os_exit(1);
    }
    heap[4096] = 42;
    if (os_sbrk(-4096) != (long)(heap + 8192) ||
        os_sbrk(4096) != (long)(heap + 4096) || heap[4096] != 0 ||
        os_sbrk(-8192) != (long)(heap + 8192)) {
        os_puts("[verify] heap shrink and regrow FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] user heap grow shrink regrow ok\n");
}
#endif

#if defined(MONO_VERIFY) && defined(PLATFORM_ZYNQ) && MONO_SCHED_POLICY == 0
static long start_cpu_worker(void)
{
    long pid = os_fork();
    if (pid == 0) {
        /* No syscall, manual yield or wait anywhere in this loop. */
        for (volatile unsigned i = 0; i < 120000000u; ++i) {
        }
        long n = os_syscall3(OS_SYS_VERIFY_IRQ_PREEMPTIONS, 0, 0, 0);
        os_exit(n > 0 ? 0 : 1);
    }
    return pid;
}

static void check_irq_preemption(void)
{
    long a = start_cpu_worker();
    long b = start_cpu_worker();
    int32_t sa = -1, sb = -1;
    if (a <= 0 || b <= 0 || os_waitpid(a, &sa, 0) != a ||
        os_waitpid(b, &sb, 0) != b || sa != 0 || sb != 0) {
        os_puts("[verify] ARM user IRQ preemption FAILED\n");
    } else {
        os_puts("[verify] ARM timer preempted both CPU-bound users without syscall\n");
    }
}
#endif

static void run_path(char *path, char *args)
{
    const char *argv[9];
    unsigned count = 1;
    argv[0] = path;
    while (*args) {
        while (*args == ' ') ++args;
        if (!*args) break;
        if (count == 8) {
            os_puts("too many arguments\n");
            return;
        }
        argv[count++] = args;
        while (*args && *args != ' ') ++args;
        if (*args) *args++ = '\0';
    }
    argv[count] = 0;
    long pid = os_fork();
    if (pid == 0) {
        (void)os_execv(path, argv);
        os_puts("exec: failed\n");
        os_exit(127);
    }
    if (pid < 0 || os_waitpid(pid, 0, 0) != pid) os_puts("fork/wait: failed\n");
}

int main(void)
{
    char line[128];

#ifdef MONO_VERIFY
    check_syscall_buffers();
    check_vfs();
#ifndef MONO_ROOT_VIRTIO
    check_elf_exec();
#endif
#endif
    prompt();
    for (;;) {
        long n = os_read(0, line, sizeof(line) - 1);
        char *cmd;
        char *arg;
        char *p;

        if (n <= 0) {
            continue;
        }
        line[n] = '\0';
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }

        cmd = line;
        while (*cmd == ' ') {
            cmd++;
        }
        arg = cmd;
        while (*arg != '\0' && *arg != ' ') {
            arg++;
        }
        if (*arg != '\0') {
            *arg++ = '\0';
            while (*arg == ' ') {
                arg++;
            }
        }

        if (*cmd == '\0') {
            prompt();
            continue;
        }

        if (os_strcmp(cmd, "help") == 0) {
            os_puts("commands: help ps cat echo fork_test mkdir exit write sync\n");
        } else if (os_strcmp(cmd, "ps") == 0) {
            os_ps();
        } else if (os_strcmp(cmd, "cat") == 0) {
            long fd = os_open(arg, 0);
            if (fd < 0) {
                os_puts("cat: cannot open\n");
            } else {
                char buf[128];
                long r;
                while ((r = os_read(fd, buf, sizeof(buf))) > 0) {
                    os_write(1, buf, (unsigned long)r);
                }
                os_close(fd);
            }
        } else if (os_strcmp(cmd, "echo") == 0) {
            os_puts(arg);
            os_puts("\n");
        } else if (os_strcmp(cmd, "fork_test") == 0) {
            long pid = os_fork();
            if (pid == 0) {
                os_puts("fork_test: child\n");
#ifdef MONO_VERIFY
                long grandchild = os_fork();
                if (grandchild == 0) {
                    os_exit(37);
                }
                if (grandchild < 0) {
                    os_exit(24);
                }
#endif
                os_exit(23);
            } else if (pid > 0) {
                os_puts("fork_test: parent\n");
                int32_t status = -1;
#ifdef MONO_VERIFY
                if (os_waitpid(pid, (int32_t *)(uintptr_t)UINTPTR_MAX, 0) != OS_EFAULT) {
                    os_puts("fork_test: failed status pointer check\n");
                }
#endif
                if (os_waitpid(pid, &status, 0) != pid || status != 23) {
                    os_puts("fork_test: failed waitpid\n");
                } else {
                    os_puts("fork_test: waitpid returned exit status 23\n");
                }
#ifdef MONO_VERIFY
                int32_t orphan_status = -1;
                if (os_wait(&orphan_status) <= 0 || orphan_status != 37 ||
                    os_waitpid(-1, 0, OS_WNOHANG) != OS_ECHILD ||
                    os_waitpid(0, 0, 0) != OS_EINVAL) {
                    os_puts("[verify] orphan adoption FAILED\n");
                } else {
                    os_puts("[verify] orphan adopted and reaped by init shell\n");
#if defined(PLATFORM_ZYNQ) && MONO_SCHED_POLICY == 0
                    check_irq_preemption();
#endif
                }
#endif
            } else {
                os_puts("fork_test: failed\n");
            }
        } else if (os_strcmp(cmd, "mkdir") == 0) {
            os_puts(os_mkdir(arg) == 0 ? "mkdir: ok\n" : "mkdir: failed\n");
        } else if (os_strcmp(cmd, "sync") == 0) {
            os_puts(os_sync() == 0 ? "sync: ok\n" : "sync: failed\n");
        } else if (os_strcmp(cmd, "write") == 0) {
            char *value = arg;
            while (*value && *value != ' ') ++value;
            if (!*value) {
                os_puts("usage: write <file> <text>\n");
            } else {
                *value++ = '\0';
                long fd = os_open(arg, OS_O_WRONLY | OS_O_CREATE | OS_O_TRUNC);
                long len = (long)os_strlen(value);
                int ok = fd >= 0 && os_write((int)fd, value, (unsigned long)len) == len;
                if (fd >= 0 && os_close((int)fd) != 0) ok = 0;
                os_puts(ok ? "write: ok\n" : "write: failed\n");
            }
        } else if (os_strcmp(cmd, "exit") == 0) {
            return 0;
        } else if (*cmd == '/' || *cmd == '.') {
            run_path(cmd, arg);
        } else {
            os_puts("sh: unknown command\n");
        }

        prompt();
        p = line;
        (void)p;
    }
}
