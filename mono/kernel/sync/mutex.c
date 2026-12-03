#include "sync/mutex.h"

#include "arch.h"
#include "lib/kprintf.h"

void mutex_init(struct mutex *m)
{
    sem_init(&m->sem, 1);
    m->owner = 0;
}

void mutex_lock(struct mutex *m)
{
    uint64_t flags = arch_intr_save();
    KASSERT(m->owner != current);
    sem_wait(&m->sem);
    KASSERT(m->owner == 0);
    m->owner = current;
    arch_intr_restore(flags);
}

void mutex_unlock(struct mutex *m)
{
    uint64_t flags = arch_intr_save();
    KASSERT(current && m->owner == current);
    m->owner = 0;
    sem_post(&m->sem);
    arch_intr_restore(flags);
}
