#ifndef MONO_FPGA_DMA_H
#define MONO_FPGA_DMA_H
#include <stdint.h>

int fpga_dma_init(void);
int fpga_dma_read(void *buf, uint32_t len);
int fpga_dma_write(const void *buf, uint32_t len);
void fpga_dma_discard(int pid);
#ifdef MONO_FPGA_DMA_MOCK
void fpga_dma_selftest(void);
#endif

#endif
