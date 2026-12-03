#ifndef KERNEL_MEMORY_HEAP_H
#define KERNEL_MEMORY_HEAP_H

#include <stddef.h>

void *kmalloc(size_t size);
void *kcalloc(size_t n, size_t size);
/* NULL succeeds; invalid pointer or damaged tail guard returns -1.
 * Corrupted objects are deliberately not recycled. */
int kfree(void *ptr);
#ifdef MONO_VERIFY
void heap_selftest(void);
#endif

#endif
