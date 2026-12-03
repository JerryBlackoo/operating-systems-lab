#include "arch.h"
#if defined(MONO_FPGA_DMA_MOCK) || defined(MONO_FPGA_DMA_ZYNQ)
#include "drivers/fpga/axi_dma.h"
#endif
#include "clock/clock.h"
#if defined(MONO_FPGA_MOCK) || defined(MONO_FPGA_ZYNQ)
#include "drivers/fpga/axi_gpio.h"
#endif
#include "console.h"
#include "irq/irq.h"
#include "fs/bio.h"
#ifdef MONO_ROOT_VIRTIO
#include "block/virtio_blk.h"
#endif
#ifdef MONO_ROOT_SD
#include "drivers/block/zynq_sdhci.h"
#endif
#include "fs/fs.h"
#include "lib/kprintf.h"
#include "memory/memory.h"
#include "mm/vm.h"
#include "mm/trap_vm.h"
#include "proc/proc.h"
#include "proc/user.h"

#ifdef MONO_VERIFY
#include "tests/boot_selftest.h"
#endif

void kmain(void)
{
    console_init();

    console_write("\n");
    console_write("[boot] operating-systems-lab: minimal kernel\n");
    console_write("[boot] arch: ");
    console_write(arch_name());
    console_write("\n");
    console_write("[boot] console: ");
    console_write(arch_console_info());
    console_write("\n");
    console_write("[boot] stack set up, BSS cleared\n");
#ifdef MONO_VERIFY
    console_write("[verify] revision=" MONO_VERIFY_REV "\n");
#endif

    /* 尽早安装异常向量，启动阶段的异常也能打印原因，而不是跳到 0 地址。 */
    irq_init();
    arch_init();
    memory_init();
    vm_init();
    vm_fault_init();
#if defined(MONO_FPGA_DMA_MOCK) || defined(MONO_FPGA_DMA_ZYNQ)
    KASSERT(fpga_dma_init() == 0);
#endif
#if defined(MONO_FPGA_MOCK) || defined(MONO_FPGA_ZYNQ)
    KASSERT(fpga_gpio_init() == 0);
#endif

    bio_init();
#ifdef MONO_ROOT_VIRTIO
    struct block_device *disk = virtio_blk_init();
#elif defined(MONO_ROOT_SD)
    struct block_device *disk = zynq_sd_init();
#endif
#if defined(MONO_ROOT_VIRTIO) || defined(MONO_ROOT_SD)
    if (!disk || bio_attach(disk) != 0 || fs_mount() != 0) {
        panic("OSFS mount refused; disk was not formatted");
    }
#else
    fs_init();
    user_install_bin();
#endif

    proc_init();
#ifdef MONO_VERIFY
    boot_selftest_before_irq();
#endif

    clock_init();
    arch_irq_enable();

    console_write("[boot] hello from the kernel\n");
    console_write("[boot] starting first user program\n");

    user_init_init();
#ifdef MONO_VERIFY
    boot_selftest_after_irq();
#endif
    arch_intr_disable();
    current->state = PROC_SLEEPING;
    sched();

    panic("boot task unexpectedly resumed");
}
