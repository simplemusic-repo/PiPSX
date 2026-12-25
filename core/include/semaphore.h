/* semaphore.h -- as far as the SPU of PCSX-ReARMed needs it; core/threads.c */
#ifndef PX_SEMAPHORE_H
#define PX_SEMAPHORE_H
typedef struct { volatile int n; } sem_t;
int sem_init(sem_t *s, int shared, unsigned value);
int sem_destroy(sem_t *s);
int sem_post(sem_t *s);
int sem_wait(sem_t *s);
#endif
