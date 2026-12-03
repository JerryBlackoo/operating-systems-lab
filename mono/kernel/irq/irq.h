#ifndef MONO_IRQ_H
#define MONO_IRQ_H

#include <stdint.h>

typedef void (*irq_handler_fn)(void *context);

void irq_init(void);
int irq_register(unsigned line, irq_handler_fn fn, void *context);
int irq_handle(unsigned line);

#endif
