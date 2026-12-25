/* px_compat.h -- included first everywhere in PCSX-ReARMed: what newlib lacks */
#ifndef PX_COMPAT_H
#define PX_COMPAT_H
#ifndef __ASSEMBLER__
#include <time.h>
#include <sys/mman.h>
int nanosleep(const struct timespec *t, struct timespec *left);
#endif
#endif
