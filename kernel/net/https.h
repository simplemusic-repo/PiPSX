/* https.h -- from Pi4000: a file from the web over HTTPS (https.c), one at a
 * time, polled from the main loop. SPDX-License-Identifier: MIT */
#ifndef BM_HTTPS_H
#define BM_HTTPS_H
#include <stdint.h>

/* gets the body in pieces; anything but 0 stops the transfer (BM_HTTPS_E_SINK) */
typedef int (*bm_https_sink)(void *ctx, const uint8_t *d, uint32_t n);

#define BM_HTTPS_BUSY       0
#define BM_HTTPS_DONE       1
#define BM_HTTPS_E_NET    (-1)      /* no connection, or it broke off */
#define BM_HTTPS_E_TLS    (-2)      /* no safe connection: certificate, encryption */
#define BM_HTTPS_E_HTTP   (-3)      /* the server says no, or something odd */
#define BM_HTTPS_E_MEM    (-4)
#define BM_HTTPS_E_SINK   (-5)
#define BM_HTTPS_E_DATE   (-6)      /* a certificate is not valid today */

/* from: where in the file to begin (0: all of it). now: today in UTC seconds
   since 1970, for the certificates. */
int  bm_https_start(const char *url, uint32_t from, uint64_t now, bm_https_sink sink, void *ctx);
int  bm_https_step(void);           /* a piece of the work; BUSY, DONE or an error */
void bm_https_stop(void);
/* once the headers are in: bytes of the whole file (0: not known) and whether
   the server really began at `from` */
uint32_t bm_https_total(void);
int  bm_https_resumed(void);
int  bm_https_status(void);         /* the last answer's number: 200, 404 ... */
#endif
