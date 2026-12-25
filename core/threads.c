/*
 * threads.c -- the threads of PCSX-ReARMed on the processor cores of the Pi.
 *
 * It asks for them with frontend/pcsxr-threads.h; that file's own rthreads.c is
 * left out. Every thread has a fixed core:
 *   core 1  the PlayStation itself (kernel/threads.cpp)
 *   core 2  the GPU: nothing else, drawing takes the most time after the CPU
 *   core 3  sound, reading ahead on the disc, the compiler: short pieces of work
 * The threads of one core take turns; one that waits hands the core on.
 */
#include <stdlib.h>
#include "pipsx.h"
#include "semaphore.h"
#include "frontend/pcsxr-threads.h"

int pcsxr_sthread_core_count = 4;
void pcsxr_sthread_init(void) { pcsxr_sthread_core_count = 4; }
unsigned cpu_features_get_core_amount(void) { return 4; }

struct slock { volatile int locked; };
struct scond { volatile unsigned signals; };

struct sthread *
pcsxr_sthread_create(void (*fn)(void *), enum pcsxr_thread_type type)
{
    static const char *const name[PCSXRT_COUNT] = { "disc", "compiler", "gpu", "spu" };
    return px_thread(fn, NULL, type == PCSXRT_GPU ? 2 : 3, name[type]);
}

void sthread_join(struct sthread *t) { if (t) px_thread_join(t); }

struct slock *slock_new(void)       { return calloc(1, sizeof(struct slock)); }
void slock_free(struct slock *l)    { free(l); }
void
slock_lock(struct slock *l)
{
    if (!__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE)) return;
    while (__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE)) px_wait();
    px_go();
}
void
slock_unlock(struct slock *l)
{
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
    px_wake();
}

/* Only one thread waits at a condition at a time. It must not go on without a
   signal: gpu_async.c does not look again. */
struct scond *scond_new(void)       { return calloc(1, sizeof(struct scond)); }
void scond_free(struct scond *c)    { free(c); }
void
scond_wait(struct scond *c, struct slock *l)
{
    unsigned n = __atomic_load_n(&c->signals, __ATOMIC_ACQUIRE);
    slock_unlock(l);
    while (__atomic_load_n(&c->signals, __ATOMIC_ACQUIRE) == n) px_wait();
    px_go();
    slock_lock(l);
}
void
scond_signal(struct scond *c)
{
    __atomic_add_fetch(&c->signals, 1, __ATOMIC_RELEASE);
    px_wake();
}

int sem_init(sem_t *s, int shared, unsigned value) { (void) shared; s->n = value; return 0; }
int sem_destroy(sem_t *s)                          { (void) s; return 0; }
int
sem_post(sem_t *s)
{
    __atomic_add_fetch(&s->n, 1, __ATOMIC_RELEASE);
    px_wake();
    return 0;
}
int
sem_wait(sem_t *s)
{
    for (;;) {
        int n = __atomic_load_n(&s->n, __ATOMIC_ACQUIRE);
        if (n > 0 && __atomic_compare_exchange_n(&s->n, &n, n - 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { px_go(); return 0; }
        if (n <= 0) px_wait();
    }
}
