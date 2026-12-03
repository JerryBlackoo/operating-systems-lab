#include "tests/prodcons.h"

#include "lib/kprintf.h"
#include "proc/proc.h"
#include "sync/mutex.h"
#include "sync/sem.h"

#define BUF_N 8
#define ITEMS 1000

static int buffer[BUF_N];
static int in_index;
static int out_index;
static struct sem empty;
static struct sem full;
static struct mutex lock;
static volatile int consumed;

static void producer(void)
{
    for (int i = 0; i < ITEMS; i++) {
        sem_wait(&empty);
        mutex_lock(&lock);
        buffer[in_index] = i;
        in_index = (in_index + 1) % BUF_N;
        mutex_unlock(&lock);
        sem_post(&full);
        sched_check();
    }
    kprintf("[sync] producer done\n");
    thread_exit();
}

static void consumer(void)
{
    int last = -1;

    for (int i = 0; i < ITEMS; i++) {
        sem_wait(&full);
        mutex_lock(&lock);
        last = buffer[out_index];
        out_index = (out_index + 1) % BUF_N;
        mutex_unlock(&lock);
        sem_post(&empty);
        consumed++;
        sched_check();
        if (last != i) {
            kprintf("[sync] order error got=%d want=%d\n", last, i);
        }
    }
    kprintf("[sync] prodcons ok count=%d\n", consumed);
    thread_exit();
}

void prodcons_selftest(void)
{
    sem_init(&empty, BUF_N);
    sem_init(&full, 0);
    mutex_init(&lock);
    in_index = 0;
    out_index = 0;
    consumed = 0;

    thread_create("producer", producer);
    thread_create("consumer", consumer);
    kprintf("[sync] prodcons started: N=%d items=%d\n", BUF_N, ITEMS);
}

#ifdef MONO_VERIFY
#include "arch.h"

#define FIFO_WAITERS 3
#define FIFO_ROUNDS 4
static struct sem fifo_gate, fifo_arrived, fifo_done;
static int fifo_expected;
static int fifo_sequence;

static void fifo_waiter(void)
{
    uint64_t flags = arch_intr_save();
    int order = fifo_sequence++;
    sem_post(&fifo_arrived);
    sem_wait(&fifo_gate);
    if (order != fifo_expected) {
        panic("[verify] FIFO order changed: %d != %d", order, fifo_expected);
    }
    sem_post(&fifo_done);
    arch_intr_restore(flags);
}

static void fifo_controller(void)
{
    for (int round = 0; round < FIFO_ROUNDS; round++) {
        sem_init(&fifo_gate, 0);
        sem_init(&fifo_arrived, 0);
        sem_init(&fifo_done, 0);
        fifo_sequence = 0;
        for (int i = 0; i < FIFO_WAITERS; i++) {
            if (thread_create("fifo-wait", fifo_waiter) == 0) {
                panic("[verify] no process slot for FIFO fixture");
            }
            sem_wait(&fifo_arrived);
        }
        for (int i = 0; i < FIFO_WAITERS; i++) {
            uint64_t flags = arch_intr_save();
            fifo_expected = i;
            sem_post(&fifo_gate);
            if (fifo_gate.count != 0) {
                panic("[verify] queued permit could be stolen");
            }
            arch_intr_restore(flags);
            sem_wait(&fifo_done);
        }
        if (fifo_gate.head != 0 || fifo_gate.tail != 0) {
            panic("[verify] semaphore wait queue did not drain");
        }
    }
    kprintf("[verify] semaphore FIFO and handoff ok rounds=%d\n", FIFO_ROUNDS);
}

void sem_fifo_selftest(void)
{
    if (thread_create("fifo-verify", fifo_controller) == 0) {
        panic("[verify] no process slot for FIFO controller");
    }
}
#endif
