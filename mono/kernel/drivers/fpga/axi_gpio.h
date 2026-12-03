#ifndef MONO_AXI_GPIO_H
#define MONO_AXI_GPIO_H

#include <stdint.h>

int fpga_gpio_init(void);
int fpga_gpio_read(void *buf, uint32_t len);
int fpga_gpio_write(const void *buf, uint32_t len);
#if defined(MONO_VERIFY) && defined(MONO_FPGA_MOCK)
void fpga_gpio_selftest(void);
#endif

#endif
