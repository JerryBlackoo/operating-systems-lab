#include "drivers/fpga/axi_dma.h"

#include "arch.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "memory/memory.h"
#include "proc/proc.h"

#define DMA_MAX 128u
#define PL310_CONTROL 0xF8F02100u

static uintptr_t tx, rx;
static int owner_pid;
static uint32_t pending;
static int dead;

#ifndef MONO_FPGA_DMA_MOCK
_Static_assert((MONO_FPGA_DMA_BASE & 0xfffffu) == 0, "DMA base must be section-aligned");
_Static_assert(MONO_FPGA_DMA_BASE >= 0x40300000u && MONO_FPGA_DMA_BASE <= 0x7ff00000u,
               "DMA control base must use the board-defined PL aperture");
#ifdef MONO_FPGA_ZYNQ
_Static_assert(MONO_FPGA_DMA_BASE != MONO_FPGA_GPIO_BASE, "DMA and GPIO addresses overlap");
#endif

enum { TX_CTRL = 0x00, TX_STATUS = 0x04, TX_ADDR = 0x18, TX_LEN = 0x28,
       RX_CTRL = 0x30, RX_STATUS = 0x34, RX_ADDR = 0x48, RX_LEN = 0x58 };
enum { RUN = 1, RESET = 4, HALTED = 1, IDLE = 2, DONE = 1u << 12,
       ERROR = 0x00004770u, IRQ_ACK = 0x00007000u };

static uint32_t r(unsigned off) { return mmio_read32(MONO_FPGA_DMA_BASE + off); }
static void w(unsigned off, uint32_t v) { mmio_write32(MONO_FPGA_DMA_BASE + off, v); }

static int reset_dma(void)
{
    w(TX_CTRL, RESET); /* reset either channel resets the whole DMA engine */
    for (unsigned i = 0; i < 2000000u; ++i) {
        if (!(r(TX_CTRL) & RESET) && !(r(RX_CTRL) & RESET)) return 0;
    }
    return -1;
}

static int transfer(uint32_t len)
{
    w(TX_STATUS, IRQ_ACK);
    w(RX_STATUS, IRQ_ACK);
    w(RX_CTRL, RUN);
    w(TX_CTRL, RUN);
    for (unsigned i = 0; i < 2000000u; ++i) {
        uint32_t a = r(TX_STATUS), b = r(RX_STATUS);
        if ((a | b) & ERROR) goto fault;
        if (!((a | b) & HALTED)) goto running;
    }
    goto fault;
running:
    w(RX_ADDR, (uint32_t)rx);
    w(RX_LEN, len);
    w(TX_ADDR, (uint32_t)tx);
    w(TX_LEN, len);
    for (unsigned i = 0; i < 2000000u; ++i) {
        uint32_t a = r(TX_STATUS), b = r(RX_STATUS);
        if ((a | b) & ERROR) break;
        if ((a & b & (IDLE | DONE)) == (IDLE | DONE)) {
            w(TX_STATUS, IRQ_ACK);
            w(RX_STATUS, IRQ_ACK);
            if (r(RX_LEN) == len) return 0;
            break;
        }
    }
fault:
    if (reset_dma() != 0) dead = 1;
    /* DMA pages remain pinned for the boot even if hardware couldn't stop. */
    return -1;
}
#else
static int mock_fail;
static int transfer(uint32_t len)
{
    if (mock_fail) return -1;
    memcpy((void *)rx, (const void *)tx, len);
    arch_dma_prepare(rx, len, 0); /* make the mock CPU writes visible like device writes */
    return 0;
}
#endif

int fpga_dma_init(void)
{
#ifndef MONO_FPGA_DMA_MOCK
    /* HP-port DMA is noncoherent. We handle L1 but do not own PL310. */
    if ((mmio_read32(PL310_CONTROL) & 1u) || reset_dma() != 0) return -1;
#endif
    tx = (uintptr_t)pmm_alloc_page();
    rx = (uintptr_t)pmm_alloc_page();
    if (!tx || !rx) {
        pmm_free_page(tx);
        pmm_free_page(rx);
        return -1;
    }
    return 0;
}

int fpga_dma_write(const void *buf, uint32_t len)
{
    if (!current || dead || !tx || !rx || len == 0 || len > DMA_MAX || (len & 3u)) return -1;
    uint64_t flags = arch_intr_save();
    if (pending && current->pid != owner_pid) {
        arch_intr_restore(flags);
        return -1;
    }
    pending = 0;
    memcpy((void *)tx, buf, len);
    arch_dma_prepare(tx, len, 0);
    arch_dma_prepare(rx, len, 1);
    int rc = transfer(len);
    arch_dma_finish(rx, len);
    if (rc == 0) {
        pending = len;
        owner_pid = current->pid;
    }
    arch_intr_restore(flags);
    return rc == 0 ? (int)len : -1;
}

int fpga_dma_read(void *buf, uint32_t len)
{
    uint64_t flags = arch_intr_save();
    if (!current || !pending || owner_pid != current->pid || len < pending) {
        arch_intr_restore(flags);
        return -1;
    }
    uint32_t n = pending;
    memcpy(buf, (const void *)rx, n);
    pending = 0;
    arch_intr_restore(flags);
    return (int)n;
}

void fpga_dma_discard(int pid)
{
    uint64_t flags = arch_intr_save();
    if (owner_pid == pid) pending = 0;
    arch_intr_restore(flags);
}

#if defined(MONO_FPGA_DMA_MOCK) && defined(MONO_VERIFY)
void fpga_dma_selftest(void)
{
    char out[8] = {0};
    mock_fail = 1;
    KASSERT(fpga_dma_write("loop", 4) < 0 && fpga_dma_read(out, sizeof(out)) < 0);
    mock_fail = 0;
    KASSERT(fpga_dma_write("loop", 3) < 0);
    KASSERT(fpga_dma_write("loop", 4) == 4 &&
            fpga_dma_read(out, sizeof(out)) == 4 && memcmp(out, "loop", 4) == 0);
    KASSERT(fpga_dma_read(out, sizeof(out)) < 0);
    kprintf("[verify] FPGA DMA mock bounce buffers and failure isolation ok\n");
}
#endif
