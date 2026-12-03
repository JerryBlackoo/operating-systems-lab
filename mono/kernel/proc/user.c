#include "proc/user.h"

#include "console.h"
#include "fs/fs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "memory/heap.h"
#include "mm/trap_vm.h"
#include "mm/address_space.h"
#include "mm/uaccess.h"
#include "mm/vm.h"
#include "proc/proc.h"
#include "shared/abi/syscall.h"
#ifdef MONO_VERIFY
#include "syscall/syscall.h"
#endif

/* fork 时子进程继承父进程的 fd 槽位；打开文件由 refs 共享。 */
static void proc_fd_copy(struct proc *child, struct proc *parent)
{
    for (int fd = 0; fd < VFS_MAX_FD; fd++) {
        int slot = parent->fds.slots[fd];
        struct file *f;

        if (slot <= 0) {
            child->fds.slots[fd] = slot;
            continue;
        }
        f = fs_file_at(slot - 1);
        if (f == 0 || f->used == 0) {
            continue;
        }
        fs_file_dup(f);
        child->fds.slots[fd] = slot;
    }
}

/* An unpublished child owns all mapped user pages and, on RISC-V, its swap copies. */
static void discard_child(struct proc *child)
{
    vm_swap_release(child);
    mm_destroy(child->mm);
    mm_switch_proc(child, 0);
    proc_free(child);
}

extern char _user_hello_start[];
extern char _user_hello_end[];
extern char _user_forktest_start[];
extern char _user_forktest_end[];
extern char _user_faulttest_start[];
extern char _user_faulttest_end[];
extern char _user_init_start[];
extern char _user_init_end[];
extern char _user_sh_start[];
extern char _user_sh_end[];

struct user_image {
    const char *name;
    uint8_t *start;
    uint8_t *end;
};

static struct user_image images[] = {
    {"hello", (uint8_t *)_user_hello_start, (uint8_t *)_user_hello_end},
    {"forktest", (uint8_t *)_user_forktest_start, (uint8_t *)_user_forktest_end},
    {"faulttest", (uint8_t *)_user_faulttest_start, (uint8_t *)_user_faulttest_end},
    {"init", (uint8_t *)_user_init_start, (uint8_t *)_user_init_end},
    {"sh", (uint8_t *)_user_sh_start, (uint8_t *)_user_sh_end},
};

static struct user_image *find_image(const char *name)
{
    for (uint64_t i = 0; i < sizeof(images) / sizeof(images[0]); i++) {
        if (strcmp(images[i].name, name) == 0) {
            return &images[i];
        }
    }
    return 0;
}

static struct mm_struct *prepare_exec_image(struct user_image *img)
{
    int error;
    const char *argv[] = {img->name};
    return mm_create(img->start, (uint64_t)(img->end - img->start), 1, argv, &error);
}

static struct mm_struct *load_exec(const char *name, unsigned argc,
                                   const char *const *argv, int *error)
{
    if (!argc) {
        argc = 1;
        argv = &name;
    }
    for (const char *p = name; ; ++p) {
        if (*p == '/') {
            break;
        }
        if (!*p) {
            struct user_image *img = find_image(name);
            if (img) {
                return mm_create(img->start, (uint64_t)(img->end - img->start),
                                 argc, argv, error);
            }
            break;
        }
    }
    struct vpath path;
    struct os_stat st;
    *error = vfs_lookup(current->cwd, name, &path);
    if (*error != 0) return 0;
    *error = vfs_stat(path, &st);
    if (*error != 0) return 0;
    if (st.type != OS_FT_REG || (st.mode & 0500) != 0500) {
        *error = OS_EPERM;
        return 0;
    }
    if (!st.size || st.size > 576u * 1024u) {
        *error = OS_ENOEXEC;
        return 0;
    }
    void *image = kmalloc(st.size);
    if (!image) {
        *error = OS_ENOMEM;
        return 0;
    }
    struct mm_struct *mm = 0;
    if (fs_read(path.ino, 0, image, st.size) == (int)st.size) {
        mm = mm_create(image, st.size, argc, argv, error);
    } else {
        *error = OS_EIO;
    }
    KASSERT(kfree(image) == 0);
    return mm;
}

void user_install_bin(void)
{
    int dir = fs_create_at(0, "bin", 2, 0755);
    KASSERT(dir > 0);
    const char *const names[] = {"hello", "faulttest", "forktest"};
    const char *const paths[] = {"hello", "memtest", "forktest"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        struct user_image *img = find_image(names[i]);
        int ino = fs_create_at(dir, paths[i], 1, 0755);
        KASSERT(img && ino > 0);
        uint32_t size = (uint32_t)(img->end - img->start);
        KASSERT(fs_write(ino, 0, img->start, size) == (int)size);
    }
}

int user_exec_current(const char *name)
{
    return user_exec_args(name, 0, 0);
}

#ifndef PLATFORM_ZYNQ

#include "arch/riscv/csr.h"

static void build_initial_frame(struct proc *p)
{
    /* 初始 trap frame 放在内核栈顶下方，与 trap_entry 的布局一致；
     * forkret 是汇编叶子函数，用 sp - TRAP_FRAME_SIZE 定位它，
     * 因此第一次调度时 sp 必须给内核栈顶。 */
    p->tf = (struct trap_frame *)((uint8_t *)proc_kstack_top(p) - TRAP_FRAME_SIZE);
    memset(p->tf, 0, TRAP_FRAME_SIZE);
    p->tf->x[2] = p->mm->initial_sp;
    p->tf->sepc = p->mm->entry;
    p->tf->x[10] = p->mm->argc;
    p->tf->x[11] = p->mm->argv;
    p->tf->sstatus = SSTATUS_SPIE;
    p->ctx.ra = (uint64_t)(uintptr_t)forkret;
    p->ctx.sp = (uint64_t)(uintptr_t)proc_kstack_top(p);
    sched_make_ready(p);
}

static struct proc *user_create(const char *name, const char *image)
{
    struct user_image *img = find_image(image);
    struct proc *p;

    if (img == 0) {
        kprintf("[user] cannot create %s: unknown image\n", name);
        return 0;
    }
    p = proc_alloc();
    if (p == 0) {
        kprintf("[user] no free proc slot for %s\n", name);
        return 0;
    }
    strncpy(p->name, name, sizeof(p->name) - 1);
    p->is_user = 1;
    struct mm_struct *mm = prepare_exec_image(img);
    if (!mm) {
        kprintf("[user] cannot load %s\n", name);
        proc_free(p);
        return 0;
    }
    mm_switch_proc(p, mm);
    build_initial_frame(p);
    kprintf("[user] %s pid=%d code=%d bytes at 0x40000000 pt=",
            name, p->pid, (int)(img->end - img->start));
    console_write_hex(p->pagetable);
    console_write(" code_pa=");
    console_write_hex(vm_translate(p->pagetable, USER_BASE));
    console_write("\n");
    return p;
}

/* forkret 由 arch/riscv/trap.S 提供：它不起栈帧，直接从内核栈顶
 * 下方的初始 trap frame 返回用户态。 */

void user_hello_init(void)
{
    user_create("hello", "hello");
}

void user_fork_init(void)
{
    user_create("forktest", "forktest");
}

void user_fault_init(void)
{
    user_create("faulttest", "faulttest");
}

void user_init_init(void)
{
    proc_register_reaper(user_create("init", "init"));
}

struct proc *proc_fork(void)
{
    struct proc *parent = current;
    struct proc *child = proc_alloc();
    uint64_t sample_va = USER_BASE;

    if (child == 0) {
        return 0;
    }
    strncpy(child->name, "child", sizeof(child->name) - 1);
    child->is_user = 1;
    child->parent = parent;
    if (mm_clone(parent, child) != 0) {
        discard_child(child);
        return 0;
    }

    child->tf = (struct trap_frame *)((uint8_t *)proc_kstack_top(child) - TRAP_FRAME_SIZE);
    memcpy(child->tf, parent->tf, TRAP_FRAME_SIZE);
    child->tf->x[10] = 0;
    child->ctx.ra = (uint64_t)(uintptr_t)forkret;
    child->ctx.sp = (uint64_t)(uintptr_t)proc_kstack_top(child);
    child->cwd = parent->cwd;
    proc_fd_copy(child, parent);
    sched_make_ready(child);

    if (parent->mm->areas[MM_HEAP].end > USER_HEAP_BASE) {
        sample_va = USER_HEAP_BASE;
    }
    kprintf("[vm] fork parent pid=%d child pid=%d va=", parent->pid, child->pid);
    console_write_hex(sample_va);
    console_write(" pa=");
    console_write_hex(vm_translate(parent->pagetable, sample_va));
    console_write("/");
    console_write_hex(vm_translate(child->pagetable, sample_va));
    console_write("\n");
    return child;
}

int user_exec_args(const char *name, unsigned argc, const char *const *argv)
{
    struct mm_struct *old = current->mm;
    int error;
    struct mm_struct *mm = load_exec(name, argc, argv, &error);
    if (!mm) return error;

    mm_switch_proc(current, mm);
    current->heap_pages = 0;
    current->vm_fault_count = 0;
    current->vm_evict_count = 0;
    strncpy(current->name, name, sizeof(current->name) - 1);
    vm_switch(mm->root);
    vm_swap_release(current);
    mm_destroy(old);

    /* exec 后新程序不应继承旧程序的通用寄存器；trap_return 会恢复整帧。 */
    memset(current->tf, 0, TRAP_FRAME_SIZE);
    current->tf->sepc = mm->entry;
    current->tf->x[2] = mm->initial_sp;
    current->tf->x[10] = mm->argc;
    current->tf->x[11] = mm->argv;
    current->tf->sstatus = SSTATUS_SPIE;

    kprintf("[user] exec %s pid=%d\n", name, current->pid);
    return 0;
}

#else /* PLATFORM_ZYNQ */

void *proc_kstack_base(struct proc *p);

void forkret(void)
{
    arm_enter_user(current->tf, proc_kstack_top(current));
}

void arm_prepare_syscall(uint32_t pc, uint32_t spsr, uint32_t sp,
                         const uint32_t *regs, uint32_t user_lr)
{
    for (int i = 0; i < 13; i++) {
        current->tf->r[i] = regs[i];
    }
    current->tf->sp = sp;
    /* User LR 是每个进程独立的上下文，不能随其他用户进程的 bl/bx 被覆盖。 */
    current->tf->lr = user_lr;
    current->tf->pc = pc;
    current->tf->cpsr = spsr;
}

static void build_user_frame(struct proc *p)
{
    /* 放在内核栈底部，避免 forkret/C 调用的栈增长覆盖 trap frame。 */
    p->tf = (struct trap_frame *)proc_kstack_base(p);
    memset(p->tf, 0, sizeof(*p->tf));
    p->tf->pc = (uint32_t)p->mm->entry;
    p->tf->sp = (uint32_t)p->mm->initial_sp;
    p->tf->r[0] = p->mm->argc;
    p->tf->r[1] = (uint32_t)p->mm->argv;
    p->tf->cpsr = 0x10;
    p->ctx.lr = (uint32_t)(uintptr_t)forkret;
    p->ctx.sp = (uint32_t)(uintptr_t)proc_kstack_top(p);
    sched_make_ready(p);
}

static struct proc *user_create(const char *name, const char *image)
{
    struct user_image *img = find_image(image);
    struct proc *p;

    if (img == 0) {
        return 0;
    }
    p = proc_alloc();
    if (p == 0) {
        kprintf("[user] no free proc slot for %s\n", name);
        return 0;
    }
    strncpy(p->name, name, sizeof(p->name) - 1);
    p->is_user = 1;
    struct mm_struct *mm = prepare_exec_image(img);
    if (!mm) {
        proc_free(p);
        return 0;
    }
    mm_switch_proc(p, mm);
    build_user_frame(p);
    kprintf("[user] ARM %s pid=%d code=%d bytes at 0x40000000\n",
            name, p->pid, (int)(img->end - img->start));
    return p;
}

void user_hello_init(void)
{
    user_create("hello", "hello");
}

void user_fork_init(void)
{
    user_create("forktest", "forktest");
}

void user_fault_init(void)
{
    user_create("faulttest", "faulttest");}

void user_init_init(void)
{
    proc_register_reaper(user_create("init", "init"));
}

struct proc *proc_fork(void)
{
    struct proc *parent = current;
    struct proc *child = proc_alloc();

    if (child == 0) {
        return 0;
    }
    strncpy(child->name, "child", sizeof(child->name) - 1);
    child->is_user = 1;
    child->parent = parent;
    if (mm_clone(parent, child) != 0) {
        discard_child(child);
        return 0;
    }

    child->tf = (struct trap_frame *)proc_kstack_base(child);
    memcpy(child->tf, parent->tf, sizeof(*child->tf));
    child->tf->r[0] = 0;
    child->ctx.lr = (uint32_t)(uintptr_t)forkret;
    child->ctx.sp = (uint32_t)(uintptr_t)proc_kstack_top(child);
    child->cwd = parent->cwd;
    proc_fd_copy(child, parent);
    sched_make_ready(child);

    kprintf("[vm] ARM fork parent pid=%d child pid=%d\n", parent->pid, child->pid);
    return child;
}

int user_exec_args(const char *name, unsigned argc, const char *const *argv)
{
    struct mm_struct *old = current->mm;
    int error;
    struct mm_struct *mm = load_exec(name, argc, argv, &error);
    if (!mm) return error;

    mm_switch_proc(current, mm);
    current->heap_pages = 0;
    current->vm_fault_count = 0;
    current->vm_evict_count = 0;
    strncpy(current->name, name, sizeof(current->name) - 1);
    vm_switch(mm->root);
    mm_destroy(old);

    /* 丢弃当前 SVC 帧，直接从新镜像入口返回用户态。 */
    memset(current->tf->r, 0, sizeof(current->tf->r));
    current->tf->pc = (uint32_t)mm->entry;
    current->tf->sp = (uint32_t)mm->initial_sp;
    current->tf->r[0] = mm->argc;
    current->tf->r[1] = (uint32_t)mm->argv;
    current->tf->lr = 0;
    current->tf->cpsr = 0x10;
    arm_enter_user(current->tf, proc_kstack_top(current));
    return 0;
}

#endif

#ifdef MONO_VERIFY
static unsigned used_proc_slots(void)
{
    unsigned n = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        if (proc_at(i)->state != PROC_UNUSED) {
            n++;
        }
    }
    return n;
}

static void swap_backing_selftest(void)
{
    struct proc *kernel = current;
    uint64_t before = pmm_free_page_count();
    unsigned slots = used_proc_slots();
    struct proc *parent = user_create("swap-verify", "hello");
    if (parent == 0) {
        panic("[verify] no process for swap fixture");
    }
    current = parent;
    const unsigned heap_pages = USER_PAGE_LIMIT + 4;
    KASSERT(mm_resize_heap(parent, USER_HEAP_BASE + heap_pages * PAGE_SIZE) == 0);
    for (unsigned i = 0; i < heap_pages; i++) {
        uint64_t va = USER_HEAP_BASE + i * PAGE_SIZE;
        if (!vm_handle_fault(va, 1, 0)) {
            panic("[verify] swap fixture allocation");
        }
        *(volatile uint8_t *)(uintptr_t)vm_translate(parent->pagetable, va) = (uint8_t)(i + 1);
    }

    uint64_t swapped = USER_HEAP_BASE;
    while (swapped < parent->mm->areas[MM_HEAP].end && vm_translate(parent->pagetable, swapped) != 0) {
        swapped += PAGE_SIZE;
    }
    if (swapped == parent->mm->areas[MM_HEAP].end || parent->heap_pages != USER_PAGE_LIMIT) {
        panic("[verify] fixture did not exercise eviction");
    }
    uint8_t expected = (uint8_t)((swapped - USER_HEAP_BASE) / PAGE_SIZE + 1);
    struct proc *child = proc_fork();
    if (child == 0 || vm_translate(child->pagetable, swapped) != 0) {
        panic("[verify] fork did not retain swapped state");
    }
    current = child;
    unsigned lookups = vm_swap_lookup_count();
    if (!vm_handle_fault(swapped, 1, 0) || vm_swap_lookup_count() != lookups + 1 ||
        child->heap_pages != USER_PAGE_LIMIT) {
        panic("[verify] child swap-in used more than one slot lookup or lost accounting");
    }
    volatile uint8_t *child_byte = (volatile uint8_t *)(uintptr_t)vm_translate(child->pagetable, swapped);
    if (*child_byte != expected) {
        panic("[verify] child swap contents");
    }
    *child_byte = (uint8_t)(expected ^ 0xff);
    proc_exit_cleanup();
    proc_free(child);

    current = parent;
    lookups = vm_swap_lookup_count();
    if (!vm_handle_fault(swapped, 0, 0) || vm_swap_lookup_count() != lookups + 1 ||
        *(volatile uint8_t *)(uintptr_t)vm_translate(parent->pagetable, swapped) != expected ||
        parent->heap_pages != USER_PAGE_LIMIT) {
        panic("[verify] parent swap contents or accounting");
    }
    /* A shrink before regrow must discard backing even for non-resident pages. */
    uintptr_t remaining_swapped = USER_HEAP_BASE;
    while (remaining_swapped < parent->mm->areas[MM_HEAP].end && vm_translate(parent->pagetable, remaining_swapped) != 0) {
        remaining_swapped += PAGE_SIZE;
    }
    if (remaining_swapped >= parent->mm->areas[MM_HEAP].end) {
        panic("[verify] no swapped page for shrink");
    }
    uint64_t old_top = parent->mm->areas[MM_HEAP].end;
    KASSERT(mm_resize_heap(parent, USER_HEAP_BASE) == 0);
    if (vm_handle_fault(remaining_swapped, 0, 0)) {
        panic("[verify] shrunk heap still accepted a fault");
    }
    KASSERT(mm_resize_heap(parent, old_top) == 0);
    if (parent->heap_pages != 0 || !vm_handle_fault(remaining_swapped, 0, 0) ||
        *(volatile uint8_t *)(uintptr_t)vm_translate(parent->pagetable, remaining_swapped) != 0) {
        panic("[verify] shrink/regrow exposed stale data");
    }
    proc_exit_cleanup();
    proc_free(parent);
    current = kernel;
    if (pmm_free_page_count() != before || used_proc_slots() != slots) {
        panic("[verify] backing store fixture leaked pages or process slots");
    }
    kprintf("[verify] indexed swap ok heap_pages=%d lookups_per_swapin=1\n", (int)heap_pages);
}

static void address_space_selftest(struct proc *p)
{
    const struct vm_area *heap = &p->mm->areas[MM_HEAP];
    uint64_t guard = USER_STACK_TOP - 2 * PAGE_SIZE;
    unsigned flags;
    uint64_t pa;
    char byte = 0;

    KASSERT(vm_lookup(p->pagetable, USER_STACK_TOP - 1, &pa, &flags) &&
            (flags & (VM_USER | VM_READ | VM_WRITE | VM_EXEC)) == (VM_USER | VM_READ | VM_WRITE));
    KASSERT(vm_lookup(p->pagetable, p->mm->entry, &pa, &flags) &&
            (flags & (VM_USER | VM_READ | VM_WRITE | VM_EXEC)) ==
                (VM_USER | VM_READ | VM_EXEC));
    KASSERT(copy_to_user(p->pagetable, p->mm->entry, &byte, 1) != 0);
    int err = 0;
    KASSERT(!mm_create("BAD", 3, 0, 0, &err) && err == OS_ENOEXEC);
    KASSERT(!vm_lookup(p->pagetable, guard, &pa, &flags));
    KASSERT(mm_find_area(p->mm, guard) == 0 &&
            copy_from_user(p->pagetable, &byte, guard, 1) != 0);
    KASSERT(mm_resize_heap(p, USER_HEAP_LIMIT + 1) != 0 && heap->end == USER_HEAP_BASE);
    KASSERT(mm_resize_heap(p, USER_HEAP_BASE + 2 * PAGE_SIZE) == 0);
    KASSERT(vm_translate(p->pagetable, USER_HEAP_BASE) == 0);
    KASSERT(vm_handle_fault(USER_HEAP_BASE, 0, 0) &&
            vm_handle_fault(USER_HEAP_BASE + PAGE_SIZE, 0, 0));
    uint64_t zero = vm_translate(p->pagetable, USER_HEAP_BASE);
    KASSERT(zero && zero == vm_translate(p->pagetable, USER_HEAP_BASE + PAGE_SIZE));
    KASSERT(vm_set_young(p->pagetable, USER_HEAP_BASE + PAGE_SIZE, 0) == 1 &&
            vm_handle_fault(USER_HEAP_BASE + PAGE_SIZE, 0, 0) &&
            vm_set_young(p->pagetable, USER_HEAP_BASE + PAGE_SIZE, 1) == 1);
    byte = 'y';
    KASSERT(copy_to_user(p->pagetable, USER_HEAP_BASE, &byte, 1) == 0 &&
            vm_translate(p->pagetable, USER_HEAP_BASE) != zero &&
            *(const char *)(uintptr_t)zero == 0);
    KASSERT(mm_resize_heap(p, USER_HEAP_BASE) == 0);
    kprintf("[verify] shared zero and access-bit second chance ok\n");
    kprintf("[verify] VMA guard and small user pages ok\n");
}

void user_lifecycle_selftest(void)
{
    struct proc *kmain_proc = current;
    uint64_t free_start = pmm_free_page_count();
    unsigned slots_start = used_proc_slots();
    struct proc *parent = user_create("verify", "hello");
    struct file *file = fs_file_alloc();
    if (parent == 0 || file == 0) {
        panic("[verify] cannot build lifecycle fixture");
    }
    parent->fds.slots[3] = fs_file_index(file) + 1;
    current = parent;
    address_space_selftest(parent);

    uint64_t old_pt = parent->pagetable;
    uint64_t old_code = vm_translate(old_pt, USER_BASE);
    uint64_t stack = vm_translate(old_pt, USER_STACK_TOP - PAGE_SIZE);
    uint64_t pages = pmm_free_page_count();
    unsigned slots = used_proc_slots();
    if (old_code == 0 || stack == 0 || user_exec_current("missing-image") != OS_ENOENT) {
        panic("[verify] bad initial mappings or exec lookup");
    }

    /* Successful staging supplies the exact number of allocation points to fail. */
    pmm_test_begin(-1);
    struct mm_struct *candidate = prepare_exec_image(find_image("hello"));
    unsigned exec_attempts = pmm_test_end();
    if (candidate == 0 || exec_attempts == 0) {
        panic("[verify] could not stage exec");
    }
    mm_destroy(candidate);
    for (unsigned n = 0; n < exec_attempts; n++) {
        pmm_test_begin((int)n);
        int err = user_exec_current("hello");
        pmm_test_end();
        if (err != OS_ENOMEM || parent->pagetable != old_pt || parent->mm->areas[MM_HEAP].end != USER_HEAP_BASE ||
            vm_translate(old_pt, USER_BASE) != old_code || vm_translate(old_pt, USER_STACK_TOP - PAGE_SIZE) != stack ||
            file->refs != 1 || pmm_free_page_count() != pages || used_proc_slots() != slots) {
            panic("[verify] exec rollback at allocation %d", (int)n);
        }
    }

    pmm_test_begin(-1);
    struct proc *child = proc_fork();
    unsigned fork_attempts = pmm_test_end();
    if (child == 0 || fork_attempts == 0 || file->refs != 2 ||
        vm_translate(child->pagetable, USER_BASE) != old_code) {
        panic("[verify] fork did not share the image");
    }
    struct pmm_page_info shared;
    KASSERT(pmm_page_query(stack, &shared) == 0 && shared.refs == 2);
    current = child;
    char initial = *(const char *)(uintptr_t)stack;
    char changed = (char)(initial ^ 0xff);
    pmm_test_begin(0);
    KASSERT(copy_to_user(child->pagetable, USER_STACK_TOP - PAGE_SIZE, &changed, 1) != 0);
    pmm_test_end();
    KASSERT(vm_translate(child->pagetable, USER_STACK_TOP - PAGE_SIZE) == stack &&
            pmm_page_query(stack, &shared) == 0 && shared.refs == 2);
    KASSERT(copy_to_user(child->pagetable, USER_STACK_TOP - PAGE_SIZE, &changed, 1) == 0);
    uint64_t new_code = vm_translate(child->pagetable, USER_STACK_TOP - PAGE_SIZE);
    KASSERT(new_code != stack && *(const char *)(uintptr_t)new_code == changed &&
            *(const char *)(uintptr_t)stack == initial);
    KASSERT(pmm_page_query(stack, &shared) == 0 && shared.refs == 1);
    current = parent;
    KASSERT(copy_to_user(parent->pagetable, USER_STACK_TOP - PAGE_SIZE, &initial, 1) == 0 &&
            vm_translate(parent->pagetable, USER_STACK_TOP - PAGE_SIZE) == stack);
    kprintf("[verify] COW references and copy_to_user isolation ok\n");
    current = child;
    proc_exit_cleanup();
    proc_exit_cleanup();  /* Repeated cleanup must not touch the parent's resources. */
    proc_free(child);
    current = parent;
    for (unsigned n = 0; n < fork_attempts; n++) {
        pmm_test_begin((int)n);
        struct proc *failed = proc_fork();
        pmm_test_end();
        if (failed != 0 || file->refs != 1 || vm_translate(old_pt, USER_BASE) != old_code ||
            pmm_free_page_count() != pages || used_proc_slots() != slots) {
            panic("[verify] fork rollback at allocation %d", (int)n);
        }
    }
    proc_exit_cleanup();
    proc_exit_cleanup();
    proc_free(parent);
    current = kmain_proc;
    if (file->used || pmm_free_page_count() != free_start || used_proc_slots() != slots_start) {
        panic("[verify] final lifecycle accounting");
    }
    kprintf("[verify] lifecycle rollback ok exec=%d fork=%d\n", (int)exec_attempts, (int)fork_attempts);
    swap_backing_selftest();
}
#endif
