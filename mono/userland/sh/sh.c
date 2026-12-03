#include "userland/lib.h"

#define JOB_MAX 4
static int32_t jobs[JOB_MAX][2];

static void forget_job(long child)
{
    for (unsigned i = 0; i < JOB_MAX; ++i) {
        for (unsigned j = 0; j < 2; ++j) {
            if (jobs[i][j] == child) jobs[i][j] = 0;
        }
    }
}

static void reap_jobs(void)
{
    long child;
    while ((child = os_waitpid(-1, 0, OS_WNOHANG)) > 0) forget_job(child);
}

static void put_uint(unsigned n)
{
    char digits[16];
    unsigned used = 0;
    do {
        digits[used++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (used) os_putchar(digits[--used]);
}

static int list_dir(const char *path)
{
    long fd = os_open(path ? path : ".", OS_O_RDONLY);
    if (fd < 0) return 1;
    struct os_dirent row;
    long n;
    while ((n = os_getdents((int)fd, &row, sizeof(row))) > 0) {
        os_puts(row.name);
        os_puts(row.type == OS_FT_DIR ? "/\n" : "\n");
    }
    (void)os_close((int)fd);
    return n < 0 ? 1 : 0;
}

static int cat_file(const char *path)
{
    long fd = path ? os_open(path, OS_O_RDONLY) : 0;
    if (fd < 0) return 1;
    char buf[128];
    long n, rc = 0;
    while ((n = os_read((int)fd, buf, sizeof(buf))) > 0) {
        if (os_write(1, buf, (unsigned long)n) != n) { rc = 1; break; }
    }
    if (fd != 0) (void)os_close((int)fd);
    return n < 0 || rc;
}

static int count_words(void)
{
    char buf[128];
    long n;
    unsigned words = 0, in_word = 0;
    while ((n = os_read(0, buf, sizeof(buf))) > 0) {
        for (long i = 0; i < n; ++i) {
            int space = buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\n' || buf[i] == '\r';
            if (!space && !in_word) ++words;
            in_word = !space;
        }
    }
    if (n < 0) return 1;
    os_puts("wc: ");
    put_uint(words);
    os_puts(" words\n");
    return 0;
}

struct stage {
    const char *argv[9];
    unsigned argc;
    const char *in, *out;
};

static int parse_stage(char *p, struct stage *s)
{
    int redirect = 0;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        char *token = p;
        while (*p && *p != ' ') ++p;
        if (*p) *p++ = '\0';
        if (os_strcmp(token, ">") == 0 || os_strcmp(token, "<") == 0) {
            if (redirect) return -1;
            redirect = *token;
        } else if (redirect) {
            const char **target = redirect == '<' ? &s->in : &s->out;
            if (*target) return -1;
            *target = token;
            redirect = 0;
        } else {
            if (s->argc == 8) return -1;
            s->argv[s->argc++] = token;
        }
    }
    return redirect || !s->argc ? -1 : 0;
}

static int set_redirect(const char *path, int fd)
{
    if (!path) return 0;
    long opened = os_open(path, fd == 0 ? OS_O_RDONLY : OS_O_WRONLY | OS_O_CREATE | OS_O_TRUNC);
    if (opened < 0) return 1;
    long ret = os_dup2((int)opened, fd);
    (void)os_close((int)opened);
    return ret < 0;
}

static int execute_stage(const struct stage *s)
{
    if (set_redirect(s->in, 0) || set_redirect(s->out, 1)) return 1;
    const char *name = s->argv[0];
    if (os_strcmp(name, "echo") == 0) {
        for (unsigned i = 1; i < s->argc; ++i) {
            if (i > 1) os_putchar(' ');
            os_puts(s->argv[i]);
        }
        os_putchar('\n');
        return 0;
    }
    if (os_strcmp(name, "cat") == 0) return cat_file(s->argv[1]);
    if (os_strcmp(name, "wc") == 0) return count_words();
    if (os_strcmp(name, "ls") == 0) return list_dir(s->argv[1]);
    if (name[0] == '/' || name[0] == '.') {
        (void)os_execv(name, s->argv);
    }
    os_puts("exec: failed\n");
    return 127;
}

/* returns 1 when the line contains shell operators and was handled */
static int dispatch_jobs(char *line)
{
    char *separator = 0;
    unsigned background = 0, operator_seen = 0;
    unsigned n = (unsigned)os_strlen(line);
    while (n && line[n - 1] == ' ') line[--n] = '\0';
    if (n && line[n - 1] == '&') {
        line[--n] = '\0';
        background = operator_seen = 1;
    }
    for (char *p = line; *p; ++p) {
        if (*p == '|') {
            if (separator) { os_puts("only one pipe is supported\n"); return 1; }
            separator = p;
            operator_seen = 1;
        } else if (*p == '<' || *p == '>') operator_seen = 1;
    }
    if (!operator_seen) return 0;

    struct stage a = {0}, b = {0};
    if (separator) *separator = '\0';
    if (parse_stage(line, &a) || (separator && parse_stage(separator + 1, &b)) ||
        (separator && (a.out || b.in))) {
        os_puts("invalid pipe or redirection (put spaces around < and >)\n");
        return 1;
    }
    unsigned slot = 0;
    if (background) {
        while (slot < JOB_MAX && (jobs[slot][0] || jobs[slot][1])) ++slot;
        if (slot == JOB_MAX) { os_puts("jobs: table full\n"); return 1; }
    }
    int32_t ends[2] = {-1, -1};
    if (separator && os_pipe(ends) < 0) { os_puts("pipe: failed\n"); return 1; }
    long left = os_fork();
    if (left == 0) {
        if (background && !a.in) (void)os_close(0);
        if (separator) {
            long rc = os_dup2(ends[1], 1);
            (void)os_close(ends[0]); (void)os_close(ends[1]);
            if (rc < 0) os_exit(1);
        }
        os_exit(execute_stage(&a));
    }
    long right = 0;
    if (left > 0 && separator) right = os_fork();
    if (separator && right == 0 && left > 0) {
        long rc = os_dup2(ends[0], 0);
        (void)os_close(ends[0]); (void)os_close(ends[1]);
        os_exit(rc < 0 ? 1 : execute_stage(&b));
    }
    if (separator) {
        (void)os_close(ends[0]); (void)os_close(ends[1]);
    }
    if (left < 0 || right < 0) {
        if (left > 0) (void)os_waitpid(left, 0, 0);
        os_puts("fork: failed\n");
    } else if (background) {
        jobs[slot][0] = (int32_t)left;
        jobs[slot][1] = (int32_t)right;
        os_puts("job started\n");
    } else {
        int32_t status = 0, status2 = 0;
        long got1 = os_waitpid(left, &status, 0);
        long got2 = right > 0 ? os_waitpid(right, &status2, 0) : 0;
        if (got1 != left || status || got2 != right || status2) {
            os_puts("job: exited with error\n");
        }
    }
    return 1;
}

static void prompt(void)
{
    reap_jobs();
    os_puts("sh> ");
}

#ifdef MONO_VERIFY
static void check_pipe(void)
{
    int32_t ends[2];
    char data[104];
    int passed = os_pipe(ends) == 0;
    if (passed) {
        long pid = os_fork();
        if (pid == 0) {
            (void)os_close(ends[0]);
            for (unsigned i = 0; i < sizeof(data); ++i) data[i] = 'q';
            for (unsigned i = 0; i < 13; ++i)
                if (os_write(ends[1], data, sizeof(data)) != sizeof(data)) os_exit(1);
            (void)os_close(ends[1]);
            os_exit(0);
        }
        (void)os_close(ends[1]);
        unsigned got = 0;
        long n;
        while ((n = os_read(ends[0], data, sizeof(data))) > 0) {
            for (long i = 0; i < n; ++i) passed &= data[i] == 'q';
            got += (unsigned)n;
        }
        (void)os_close(ends[0]);
        int32_t status = -1;
        passed &= n == 0 && got == 13 * sizeof(data) && pid > 0 &&
                  os_waitpid(pid, &status, 0) == pid && status == 0;
    }
    if (passed && os_pipe(ends) == 0) {
        (void)os_close(ends[0]);
        passed = os_write(ends[1], "x", 1) == OS_EPIPE && os_close(ends[1]) == 0;
    } else passed = 0;
    if (!passed) {
        os_puts("[verify] IPC pipe FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] pipe backpressure EOF and closed-reader errors ok\n");
}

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
#if !defined(MONO_ROOT_VIRTIO) && !defined(MONO_ROOT_SD)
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

#ifdef MONO_TRACE
static void stress_fork(void)
{
    /* Give detached boot fixtures time to release their resources first. */
    (void)os_sleep(5);
    /* Warm the user stack, output path, and in-kernel allocators first. */
    long pid = os_fork();
    if (pid == 0) os_exit(0);
    if (pid < 0 || os_waitpid(pid, 0, 0) != pid) {
        os_puts("stress: FAILED warmup\n");
        return;
    }
    long before = os_syscall3(OS_SYS_FREEPAGES, 0, 0, 0);
    for (unsigned i = 0; i < 128; ++i) {
        pid = os_fork();
        if (pid == 0) {
            long fd = os_open("/motd", OS_O_RDONLY);
            char c = 0;
            if (fd < 3 || os_read((int)fd, &c, 1) != 1 || c != 'W') os_exit(1);
            os_exit(0); /* fd intentionally left open: exit cleanup owns it */
        }
        int32_t status = -1;
        if (pid < 0 || os_waitpid(pid, &status, 0) != pid || status != 0) {
            os_puts("stress: FAILED child\n");
            return;
        }
    }
    if (os_syscall3(OS_SYS_FREEPAGES, 0, 0, 0) != before) {
        os_puts("stress: FAILED page count\n");
        return;
    }
    os_puts("stress: 128 fork/wait cycles with fd cleanup and stable pages\n");
}
#endif

static void gpio_info(void)
{
    long fd = os_open("/dev/fpga0", OS_O_RDONLY);
    struct os_fpga_gpio_state state;
    if (fd < 0 || os_read((int)fd, &state, sizeof(state)) != sizeof(state)) {
        if (fd >= 0) (void)os_close((int)fd);
        os_puts("gpio: unavailable\n");
        return;
    }
    (void)os_close((int)fd);
    os_puts("gpio: data=");
    put_uint(state.value);
    os_puts(" irq_events=");
    put_uint(state.irq_events);
    os_putchar('\n');
}

static void dma_test(void)
{
    long fd = os_open("/dev/fpgadma0", OS_O_RDWR);
    if (fd < 0) {
        os_puts("dma_test: unavailable\n");
        return;
    }
    char src[128], dst[128];
    int ok = 1;
    for (unsigned n = 4; n <= 128; n <<= 1) {
        for (unsigned i = 0; i < n; ++i) src[i] = (char)((i * 17u) ^ n);
        if (os_write((int)fd, src, n) != (long)n ||
            os_read((int)fd, dst, sizeof(dst)) != (long)n) {
            ok = 0;
            break;
        }
        for (unsigned i = 0; i < n; ++i) ok &= src[i] == dst[i];
        if (!ok) break;
    }
    (void)os_close((int)fd);
    os_puts(ok ? "dma_test: six loopback lengths passed\n" : "dma_test: FAILED\n");
}

int main(void)
{
    char line[128];

#ifdef MONO_VERIFY
    check_syscall_buffers();
    check_pipe();
#ifdef MONO_FPGA_DMA_MOCK
    long dma = os_open("/dev/fpgadma0", OS_O_RDWR);
    char echo[4] = {0};
    if (dma < 0 || os_write((int)dma, "abc", 4) != 4 ||
        os_read((int)dma, echo, sizeof(echo)) != sizeof(echo) ||
        os_strcmp(echo, "abc") != 0 || os_close((int)dma) != 0) {
        os_puts("[verify] DMA loopback from user FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] user DMA loopback via devfs ok\n");
#endif
#ifdef MONO_FPGA_MOCK
    long fpga = os_open("/dev/fpga0", OS_O_RDONLY);
    struct os_fpga_gpio_state gpio;
    if (fpga < 0 || os_read((int)fpga, &gpio, sizeof(gpio)) != sizeof(gpio) ||
        gpio.value != 1 || gpio.irq_events != 1 || os_close((int)fpga) != 0) {
        os_puts("[verify] fpga0 devfs FAILED\n");
        os_exit(1);
    }
    os_puts("[verify] user read /dev/fpga0 mock state and IRQ count\n");
#endif
    check_vfs();
#if !defined(MONO_ROOT_VIRTIO) && !defined(MONO_ROOT_SD)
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

        if (dispatch_jobs(line)) { prompt(); continue; }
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
            os_puts("commands: help ps cat echo fork_test mkdir exit write sync ls cd jobs wait\n");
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
        } else if (os_strcmp(cmd, "ls") == 0) {
            if (list_dir(*arg ? arg : 0) != 0) os_puts("ls: failed\n");
        } else if (os_strcmp(cmd, "cd") == 0) {
            if (os_chdir(*arg ? arg : "/") != 0) os_puts("cd: failed\n");
        } else if (os_strcmp(cmd, "jobs") == 0) {
            reap_jobs();
            for (unsigned i = 0; i < JOB_MAX; ++i) {
                if (jobs[i][0] || jobs[i][1]) {
                    os_puts("running job ");
                    put_uint(i + 1);
                    os_putchar('\n');
                }
            }
        } else if (os_strcmp(cmd, "wait") == 0) {
            while (1) {
                long pid = os_wait(0);
                if (pid <= 0) break;
                forget_job(pid);
            }
            os_puts("jobs: waited\n");
#ifdef MONO_TRACE
        } else if (os_strcmp(cmd, "trace") == 0) {
            (void)os_syscall3(OS_SYS_TRACE, os_strcmp(arg, "dump") == 0, 0, 0);
        } else if (os_strcmp(cmd, "stress") == 0) {
            stress_fork();
#endif
        } else if (os_strcmp(cmd, "gpio") == 0) {
            gpio_info();
        } else if (os_strcmp(cmd, "dma_test") == 0) {
            dma_test();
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
