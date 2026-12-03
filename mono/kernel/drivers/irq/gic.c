#include "drivers/irq/gic.h"

#include "arch.h"

#define GICD_BASE 0xF8F01000UL
#define GICC_BASE 0xF8F00100UL
#define GICD_CTLR 0x000
#define GICD_TYPER 0x004
#define GICD_ISENABLER 0x100
#define GICD_ICENABLER 0x180
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR 0x800
#define GICC_CTLR 0x000
#define GICC_PMR 0x004
#define GICC_IAR 0x00c
#define GICC_EOIR 0x010

static unsigned lines;

void gic_init(void)
{
    mmio_write32(GICC_BASE + GICC_CTLR, 0);
    mmio_write32(GICD_BASE + GICD_CTLR, 0);
    lines = ((mmio_read32(GICD_BASE + GICD_TYPER) & 31u) + 1u) * 32u;
    for (unsigned i = 0; i < lines / 32u; ++i) {
        mmio_write32(GICD_BASE + GICD_ICENABLER + i * 4u, UINT32_MAX);
    }
    mmio_write32(GICC_BASE + GICC_PMR, 0xf0);
    mmio_write32(GICC_BASE + GICC_CTLR, 1);
    mmio_write32(GICD_BASE + GICD_CTLR, 1);
}

int gic_route(unsigned irq)
{
    if (irq < 16 || irq >= lines) return -1;
    mmio_write8(GICD_BASE + GICD_IPRIORITYR + irq, 0xa0);
    if (irq >= 32) mmio_write8(GICD_BASE + GICD_ITARGETSR + irq, 1);
    mmio_write32(GICD_BASE + GICD_ISENABLER + (irq / 32) * 4, 1u << (irq % 32));
    return 0;
}

uint32_t gic_claim(void) { return mmio_read32(GICC_BASE + GICC_IAR); }
void gic_complete(uint32_t token) { mmio_write32(GICC_BASE + GICC_EOIR, token); }
