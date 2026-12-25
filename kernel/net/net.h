/* net.h -- what the network needs from the rest of the kernel (fat.cpp, ../btport.cpp) */
#ifndef PX_NET_H
#define PX_NET_H
#include <stddef.h>
#include <stdint.h>
#include "../btport.h"
#ifdef __cplusplus
extern "C" {
#endif
#ifdef BM_NET_HOST_TEST                         /* tests/net */
#include <stdio.h>
#include <stdlib.h>
#else
void *malloc(size_t n);
void  free(void *p);
int   snprintf(char *to, size_t size, const char *format, ...);
long  strtol(const char *s, char **end, int base);
#endif

int   net_english(void);
int   net_in_use(const char *path);             /* "hdd/x.img": a disk of the PC, or a file in a folder that is one */
void  net_clock(uint64_t utc, int minutes);     /* minutes: what local time is ahead */
uint32_t net_emmc_clock(void);
int   px_in_use(const char *path);           /* core/core.c */
const char *bm_net_smb_password(void);
#ifdef __cplusplus
}
#endif
#endif
