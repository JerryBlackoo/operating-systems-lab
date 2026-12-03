#ifndef KERNEL_TESTS_PRODCONS_H
#define KERNEL_TESTS_PRODCONS_H

void prodcons_selftest(void);
#ifdef MONO_VERIFY
void sem_fifo_selftest(void);
#endif

#endif
