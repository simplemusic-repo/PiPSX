/* sys/mman.h -- memory for the recompilers is always writable and executable */
#ifndef PX_MMAN_H
#define PX_MMAN_H
#include <stddef.h>
#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4
static inline int mprotect(void *p, size_t n, int prot) { (void) p; (void) n; (void) prot; return 0; }
#endif
