#include "drivers/fpga/axi_gpio.h"

#include "arch.h"
#include "irq/irq.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "shared/abi/syscall.h"

#define GPIO_DATA 0x00u
#define GPIO_TRI 0x04u
#define GPIO_GIER 0x11cu
#define GPIO_ISR 0x120u
#define GPIO_IER 0x128u
#define GPIO_CHANNEL1 1u

static unsigned events;
static int ready;

#ifdef MONO_FPGA_MOCK
#define OUTPUT_MASK 1u
static uint32_t shadow[0x12c / 4];
#else
#define OUTPUT_MASK MONO_FPGA_GPIO_MASK
_Static_assert((MONO_FPGA_GPIO_BASE & 0xfffffu) == 0, "GPIO base must be section-aligned");
_Static_assert(MONO_FPGA_GPIO_BASE >= 0x40300000u && MONO_FPGA_GPIO_BASE <= 0x7ff00000u,
               "GPIO demo uses safe board-defined PL address space, not kernel or user RAM");
_Static_assert(MONO_FPGA_GPIO_IRQ >= 32 && MONO_FPGA_GPIO_IRQ < 128, "GPIO needs a GIC SPI");
#endif

static uint32_t read_reg(unsigned off)
{
#ifdef MONO_FPGA_MOCK
    return shadow[off / 4];
#else
    return mmio_read32((uintptr_t)MONO_FPGA_GPIO_BASE + off);
#endif
}

static void write_reg(unsigned off, uint32_t value)
{
#ifdef MONO_FPGA_MOCK
    if (off == GPIO_ISR) shadow[off / 4] ^= value; /* AXI GPIO ISR is toggle-on-write */
    else shadow[off / 4] = value;
#else
    mmio_write32((uintptr_t)MONO_FPGA_GPIO_BASE + off, value);
#endif
}

#if defined(MONO_FPGA_ZYNQ) || defined(MONO_VERIFY)
static void gpio_irq(void *unused)
{
    (void)unused;
    const uint32_t pending = read_reg(GPIO_ISR) & GPIO_CHANNEL1;
    if (pending) {
        ++events;
        write_reg(GPIO_ISR, pending);
    }
}

#endif

int fpga_gpio_init(void)
{
    write_reg(GPIO_GIER, 0);
    write_reg(GPIO_IER, 0);
    write_reg(GPIO_TRI, UINT32_MAX);
    write_reg(GPIO_DATA, 0);
    write_reg(GPIO_TRI, ~(uint32_t)OUTPUT_MASK);
    uint32_t pending = read_reg(GPIO_ISR) & GPIO_CHANNEL1;
    if (pending) write_reg(GPIO_ISR, pending);
#ifndef MONO_FPGA_MOCK
    if (irq_register(MONO_FPGA_GPIO_IRQ, gpio_irq, 0) != 0) return -1;
#endif
    write_reg(GPIO_IER, GPIO_CHANNEL1);
    write_reg(GPIO_GIER, 1u << 31);
    events = 0;
    ready = 1;
    return 0;
}

int fpga_gpio_read(void *buf, uint32_t len)
{
    if (!ready || len < sizeof(struct os_fpga_gpio_state)) return -1;
    uint64_t flags = arch_intr_save();
    struct os_fpga_gpio_state out = {read_reg(GPIO_DATA), events};
    memcpy(buf, &out, sizeof(out));
    arch_intr_restore(flags);
    return sizeof(out);
}

int fpga_gpio_write(const void *buf, uint32_t len)
{
    uint32_t val;
    if (!ready || len != sizeof(val)) return -1;
    memcpy(&val, buf, sizeof(val));
    if (val & ~(uint32_t)OUTPUT_MASK) return -1;
    write_reg(GPIO_DATA, val);
    return sizeof(val);
}

#if defined(MONO_VERIFY) && defined(MONO_FPGA_MOCK)
void fpga_gpio_selftest(void)
{
    uint32_t output = 1, forbidden = 2;
    struct os_fpga_gpio_state state;
    KASSERT(fpga_gpio_write(&output, sizeof(output)) == sizeof(output));
    KASSERT(fpga_gpio_write(&forbidden, sizeof(forbidden)) < 0);
    shadow[GPIO_ISR / 4] |= GPIO_CHANNEL1;
    gpio_irq(0);
    gpio_irq(0);
    KASSERT(fpga_gpio_read(&state, sizeof(state)) == sizeof(state) &&
            state.value == output && state.irq_events == 1);
    KASSERT(read_reg(GPIO_ISR) == 0);
    kprintf("[verify] FPGA GPIO mock register masking and IRQ ack ok\n");
}
#endif
