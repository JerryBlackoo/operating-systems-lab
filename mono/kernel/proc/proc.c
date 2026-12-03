#include "proc/proc.h"

#include <limits.h>

#include "arch.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/vm.h"
#include "mm/uaccess.h"
#include "mm/trap_vm.h"
#include "shared/abi/syscall.h"
#include "syscall/syscall.h"

static struct proc procs[MAX_PROCS];
static uint8_t kstacks[MAX_PROCS][KSTACK_SIZE] __attribute__((aligned(16)));
static int next_pid = 1;
static struct proc *idle_proc;
static struct proc *user_reaper;
static struct proc *detached;

struct proc *current;

static const char *state_name(enum proc_state state)
{
    switch (state) {
    case PROC_UNUSED:
        return "UNUSED";
    case PROC_NEW:
        return "NEW";
    case PROC_READY:
        return "READY";
    case PROC_RUNNING:
        return "RUN";
    case PROC_SLEEPING:
        return "SLEEP";
    case PROC_ZOMBIE:
        return "ZOMBIE";
    default:
        return "?";
    }
}

void proc_init(void)
{
    memset(procs, 0, sizeof(procs));
    next_pid = 1;
    user_reaper = detached = 0;
    sched_init();

    struct proc *p = &procs[0];
    p->pid = 0;
    p->state = PROC_RUNNING;
    strncpy(p->name, "kmain", sizeof(p->name) - 1);
    p->pagetable = vm_kernel_pagetable();
    p->kthread_fn = 0;
    current = p;

    /* 内核主线程之后，idle 线程负责在没有可运行任务时进入 wfi。 */
    idle_proc = thread_create("idle", idle_loop);
    KASSERT(idle_proc != 0);
    sched_forget(idle_proc);
    kprintf("[proc] init: kmain pid=0, %d slots\n", MAX_PROCS);
}

/* Called under IRQ exclusion; do not wrap signed int or reuse a live PID. */
static int allocate_pid(void)
{
    for (unsigned i = 0; i <= MAX_PROCS; ++i) {
        int candidate = next_pid;
        next_pid = candidate == INT_MAX ? 1 : candidate + 1;
        if (!proc_find(candidate)) {
            return candidate;
        }
    }
    panic("PID allocation invariant");
}

/* 启动期 kmain 在开中断后仍会创建用户进程；定时器抢占可能让另一个
 * 进程在 proc_alloc 的 memset 与 state=PROC_NEW 之间看到同一个
 * UNUSED 槽位。PCB 的分配/回收必须与调度器一样关中断。 */
struct proc *proc_alloc(void)
{
    uint64_t flags = arch_intr_save();
    struct proc *result = 0;

    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].state == PROC_UNUSED) {
            struct proc *p = &procs[i];
            memset(p, 0, sizeof(*p));
            p->pid = allocate_pid();
            p->state = PROC_NEW;
            p->pagetable = vm_kernel_pagetable();
            p->tf = 0;
            p->wait_pid = -1;
            p->parent = 0;
            p->cwd = vfs_root();
            sched_set_hints(p, 10, 64, UINT64_MAX);
            for (int fd = 0; fd < VFS_MAX_FD; fd++) {
                p->fds.slots[fd] = -1;
            }
            result = p;
            break;
        }
    }
    arch_intr_restore(flags);
    return result;
}

void proc_free(struct proc *p)
{
    uint64_t flags;

    if (p == 0) {
        return;
    }
    flags = arch_intr_save();
    sched_forget(p);
    p->state = PROC_UNUSED;
    p->tf = 0;
    p->kthread_fn = 0;
    p->parent = 0;
    p->waiting_for_child = 0;
    arch_intr_restore(flags);
}

unsigned proc_slot_index(const struct proc *p)
{
    return (unsigned)(p - procs);
}

struct proc *proc_at(int index)
{
    if (index < 0 || index >= MAX_PROCS) {
        return 0;
    }
    return &procs[index];
}

struct proc *proc_find(int pid)
{
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].state != PROC_UNUSED && procs[i].pid == pid) {
            return &procs[i];
        }
    }
    return 0;
}

struct proc *proc_idle(void)
{
    return idle_proc;
}

void proc_dump(void)
{
    kprintf("[proc] pid state name\n");
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].state != PROC_UNUSED) {
            kprintf("[proc] %d %s %s\n", procs[i].pid,
                    state_name(procs[i].state), procs[i].name);
        }
    }
}

void *proc_kstack_top(struct proc *p)
{
    int index = (int)(p - procs);
    return kstacks[index] + KSTACK_SIZE;
}

void *proc_kstack_base(struct proc *p)
{
    int index = (int)(p - procs);
    return kstacks[index];
}

void proc_register_reaper(struct proc *p)
{
    uint64_t flags = arch_intr_save();
    if (p && p->is_user && p->state != PROC_UNUSED && p->state != PROC_ZOMBIE) {
        user_reaper = p;
    }
    arch_intr_restore(flags);
}

static void wake_parent(const struct proc *child)
{
    struct proc *parent = child->parent;
    if (parent && parent->state == PROC_SLEEPING && parent->waiting_for_child &&
        (parent->wait_pid == -1 || parent->wait_pid == child->pid)) {
        sched_make_ready(parent);
    }
}

static void queue_reap(struct proc *p)
{
    p->reap_next = detached;
    detached = p;
}

void proc_reap_detached(void)
{
    /* Current still owns the kernel stack until after swtch. */
    struct proc **link = &detached;
    while (*link) {
        struct proc *p = *link;
        if (p == current) {
            link = &p->reap_next;
        } else {
            *link = p->reap_next;
            p->reap_next = 0;
            proc_free(p);
        }
    }
}

void proc_terminate(int status)
{
    arch_intr_disable();
    struct proc *p = current;
    KASSERT(p && p != idle_proc && p != &procs[0]);

    if (p->is_user) {
        vm_stats_print();
        proc_exit_cleanup();
    }
    if (p == user_reaper) {
        user_reaper = 0;
    }
    for (int i = 0; i < MAX_PROCS; ++i) {
        struct proc *child = &procs[i];
        if (child->state != PROC_UNUSED && child->parent == p) {
            child->parent = user_reaper;
            if (child->state == PROC_ZOMBIE) {
                if (child->parent) {
                    wake_parent(child);
                } else {
                    queue_reap(child);
                }
            }
        }
    }
    p->exit_code = status;
    p->state = PROC_ZOMBIE;
    if (p->parent) {
        wake_parent(p);
    } else {
        queue_reap(p);
    }
    sched();
    panic("exited process resumed");
}

int64_t proc_wait(int64_t pid, uint64_t status_addr, uint64_t options)
{
    if ((pid != -1 && (pid <= 0 || pid > INT_MAX)) || options & ~((uint64_t)OS_WNOHANG)) {
        return OS_EINVAL;
    }
    uint64_t flags = arch_intr_save();
    struct proc *parent = current;
    int64_t result;

    for (;;) {
        int any = 0;
        for (int i = 0; i < MAX_PROCS; ++i) {
            struct proc *child = &procs[i];
            if (child->state == PROC_UNUSED || child->parent != parent ||
                (pid != -1 && child->pid != pid)) {
                continue;
            }
            any = 1;
            if (child->state != PROC_ZOMBIE) {
                continue;
            }
            /* Failed status copy must not consume the result. */
            int32_t status = child->exit_code;
            if (status_addr && copy_to_user(parent->pagetable, status_addr,
                                             &status, sizeof(status)) != 0) {
                result = OS_EFAULT;
            } else {
                result = child->pid;
                proc_free(child);
            }
            goto done;
        }
        if (!any || (options & OS_WNOHANG)) {
            result = any ? 0 : OS_ECHILD;
            break;
        }
        /* Atomic with the scan: a child cannot exit between looking for a
         * zombie and publishing this parent's wait condition. */
        parent->waiting_for_child = 1;
        parent->wait_pid = (int)pid;
        parent->state = PROC_SLEEPING;
        sched();
        parent->waiting_for_child = 0;
    }
done:
    arch_intr_restore(flags);
    return result;
}

#ifdef MONO_VERIFY
void proc_pid_selftest(void)
{
    int saved_next = next_pid;
    struct proc *live = proc_alloc();
    KASSERT(live != 0);
    next_pid = INT_MAX;
    struct proc *last = proc_alloc();
    struct proc *wrapped = proc_alloc();
    KASSERT(last && wrapped && last->pid == INT_MAX && wrapped->pid > 0 &&
            wrapped->pid != live->pid && wrapped->pid != idle_proc->pid);
    proc_free(wrapped);
    proc_free(last);
    proc_free(live);
    next_pid = saved_next;
    kprintf("[verify] PID wrap skips live process IDs\n");
}
#endif
