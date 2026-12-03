#ifndef MONO_GIC_H
#define MONO_GIC_H
#include <stdint.h>
void gic_init(void);
int gic_route(unsigned irq);
uint32_t gic_claim(void);
void gic_complete(uint32_t token);
#endif
