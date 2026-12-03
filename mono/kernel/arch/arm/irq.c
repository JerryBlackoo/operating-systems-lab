#include "arch/arm/irq.h"

#include "arch.h"
#include "arch/arm/trap.h"
#include "drivers/irq/gic.h"
#include "irq/irq.h"
#include "console.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/trap_vm.h"
#include "proc/proc.h"
#include "syscall/syscall.h"

int irq_dispatch(const struct trap_frame *frame)
{
    uint32_t iar = gic_claim();
    unsigned id = iar & 0x3ff;
    if (id >= 1020) return 0;
    if (!irq_handle(id)) {
        console_write("[irq] unexpected interrupt ");
        console_write_dec(id);
        console_write("\n");
    }
    gic_complete(iar);
    if (id == arch_timer_irq() && (frame->cpsr & 0x1fu) == 0x10u &&
        current && current->tf && sched_can_preempt()) {
        memcpy(current->tf, frame, sizeof(*frame));
        current->irq_preemptions++;
        return 1;
    }
    return 0;
}

/* The vector releases the banked IRQ stack and switches to SVC first. */
__attribute__((noreturn)) void arm_irq_resume(void)
{
    sched_check();
    arm_enter_user(current->tf, proc_kstack_top(current));
}

static uint32_t read_dfsr(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(value));
    return value;
}

static uint32_t read_dfar(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(value));
    return value;
}

static uint32_t read_ifsr(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(value));
    return value;
}

static uint32_t read_ifar(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(value));
    return value;
}

int arm_try_user_abort(uint32_t kind)
{
    uint32_t fsr = kind == 2 ? read_dfsr() : read_ifsr();
    uint32_t status = (fsr & 0xf) | ((fsr >> 6) & 0x10);
    /* Access flag (3/6), translation (5/7), and permission (13/15) are
     * recoverable only when the owning VMA permits the attempted access. */
    if (status != 3 && status != 6 && status != 5 && status != 7 &&
        status != 13 && status != 15) {
        return 0;
    }
    return vm_handle_fault(kind == 2 ? read_dfar() : read_ifar(),
                           kind == 2 && (fsr & (1u << 11)), kind == 1);
}

__attribute__((noreturn)) void arm_fault(const char *name, uint32_t lr,
                                         uint32_t spsr, uint32_t kind)
{
    console_write("[exception] ");
    console_write(name);
    console_write("\n");
    console_write("[exception] lr=");
    console_write_hex(lr);
    console_write(" spsr=");
    console_write_hex(spsr);

    if (kind == 1) {
        console_write(" ifsr=");
        console_write_hex(read_ifsr());
        console_write(" ifar=");
        console_write_hex(read_ifar());
    } else if (kind == 2) {
        console_write(" dfsr=");
        console_write_hex(read_dfsr());
        console_write(" dfar=");
        console_write_hex(read_dfar());
    }

    console_write("\n");
    panic("ARM kernel exception");
}

/* 由 vectors.S 的 user_fault_entry 在 SVC 模式下调用：此时 SVC sp 是
 * 该进程的内核栈顶。回收用户地址空间后转为僵尸并让出 CPU。 */
__attribute__((noreturn)) void arm_user_fault_kill(const char *name,
                                                   uint32_t pc, uint32_t spsr)
{
    if (current == 0) {
        arch_halt();
    }

    console_write("[exception] user ");
    console_write(name);
    console_write(" pid=");
    console_write_dec((uint64_t)current->pid);
    console_write(" pc=");
    console_write_hex(pc);
    console_write(" spsr=");
    console_write_hex(spsr);
    console_write("\n");

    proc_terminate(-1);
}
