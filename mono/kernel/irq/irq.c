#include "irq/irq.h"

#include "arch.h"
#include "lib/string.h"
#include "trace/trace.h"

#define IRQ_LINES 128u
struct irq_entry { irq_handler_fn fn; void *context; };
static struct irq_entry handlers[IRQ_LINES];

void irq_init(void)
{
    memset(handlers, 0, sizeof(handlers));
}

int irq_register(unsigned line, irq_handler_fn fn, void *context)
{
    if (!fn || line >= IRQ_LINES) return -1;
    uint64_t flags = arch_intr_save();
    if (handlers[line].fn || arch_irq_route(line) != 0) {
        arch_intr_restore(flags);
        return -1;
    }
    handlers[line] = (struct irq_entry){fn, context};
    arch_intr_restore(flags);
    return 0;
}

int irq_handle(unsigned line)
{
    if (line >= IRQ_LINES || !handlers[line].fn) return 0;
    uint64_t start = trace_now();
    handlers[line].fn(handlers[line].context);
    trace_end(TRACE_IRQ, start, line);
    return 1;
}
