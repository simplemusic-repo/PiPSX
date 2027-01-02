/* https.c (test) -- from Pi4000: net/https.c with its real lwIP side on the PC. lwIP talks
 * to itself over its loop interface; the listening half passes everything on to
 * a socket (through a CONNECT proxy when $https_proxy is set). The name server
 * answers late, as on the air. https.sh ROOTS URL. SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#undef BYTE_ORDER
#undef LITTLE_ENDIAN
#undef BIG_ENDIAN
#include "lwip/init.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/dns.h"
#include "lwip/netif.h"
#include "lwip/timeouts.h"
#include "https.h"
void kprintf(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); }
uint32_t bm_wlan_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
uint32_t sys_now(void) { return bm_wlan_ms(); } uint32_t bm_net_rand(void) { return (uint32_t)rand(); }
static long used, most;
void *bm_tls_calloc(size_t n, size_t s) { size_t *p = calloc(1, n * s + 16); *p = n * s; used += (long)*p; if (used > most) most = used; return p + 2; }
void bm_tls_free(void *p) { if (!p) return; size_t *q = (size_t *)p - 2; used -= (long)*q; free(q); }
static char host[256]; static dns_found_callback cb; static void *cb_a; static uint32_t cb_t;
err_t test_dns(const char *h, ip_addr_t *ip, dns_found_callback f, void *a) { (void)ip; snprintf(host, sizeof host, "%s", h); cb = f; cb_a = a; cb_t = bm_wlan_ms() + 30; return ERR_INPROGRESS; }
/* the far side */
static int fd = -1; static struct tcp_pcb *sp; static struct pbuf *held; static int cut_at, seen;
static void far_end(void) { if (fd >= 0) close(fd); fd = -1; if (held) { pbuf_free(held); held = 0; } if (sp) { struct tcp_pcb *p = sp; sp = 0; tcp_arg(p, 0); tcp_recv(p, 0); tcp_err(p, 0); if (tcp_close(p)) tcp_abort(p); } }
static err_t s_recv(void *a, struct tcp_pcb *p, struct pbuf *b, err_t e) { (void)a; (void)p; (void)e; if (!b) { far_end(); return ERR_OK; } if (held) pbuf_cat(held, b); else held = b; return ERR_OK; }
static void s_err(void *a, err_t e) { (void)a; (void)e; sp = 0; if (fd >= 0) close(fd); fd = -1; }
static err_t s_acc(void *a, struct tcp_pcb *p, err_t e)
{
    (void)a; (void)e; const char *x = getenv("https_proxy"); char b[600]; int n; if (!x) x = getenv("HTTPS_PROXY");
    far_end(); sp = p; tcp_recv(p, s_recv); tcp_err(p, s_err);
    const char *q = x ? strstr(x, "://") : 0; q = q ? q + 3 : x; if (q && strrchr(q, '@')) q = strrchr(q, '@') + 1;
    snprintf(b, sizeof b, "%s", q ? q : host); b[strcspn(b, "/")] = 0; char *c = strrchr(b, ':'); if (c) *c = 0;
    struct addrinfo *ai; if (getaddrinfo(b, c ? c + 1 : "443", &(struct addrinfo){ .ai_socktype = SOCK_STREAM }, &ai)) return ERR_ABRT;
    fd = socket(ai->ai_family, SOCK_STREAM, 0); n = connect(fd, ai->ai_addr, ai->ai_addrlen); freeaddrinfo(ai); if (n) return ERR_ABRT;
    if (q) { n = snprintf(b, sizeof b, "CONNECT %s:443 HTTP/1.1\r\nHost: %s:443\r\n\r\n", host, host); if (write(fd, b, (size_t)n) != n) return ERR_ABRT;
        for (n = 0; n < 500; n++) { if (read(fd, b + n, 1) != 1) break; if (n > 2 && !memcmp(b + n - 3, "\r\n\r\n", 4)) break; } }
    fcntl(fd, F_SETFL, O_NONBLOCK); return ERR_OK;
}
static void far_step(void)
{
    char b[4096];
    if (sp && held && fd >= 0) { u16_t n = pbuf_copy_partial(held, b, sizeof b, 0); ssize_t r = write(fd, b, n); if (r > 0) { tcp_recved(sp, (u16_t)r); held = pbuf_free_header(held, (u16_t)r); } }
    while (sp && fd >= 0 && tcp_sndbuf(sp) > sizeof b && tcp_sndqueuelen(sp) < 40) {
        ssize_t r = read(fd, b, sizeof b); if (r == 0) { far_end(); break; } if (r < 0) break;
        seen += (int)r; if (cut_at && seen > cut_at) { struct tcp_pcb *p = sp; sp = 0; tcp_err(p, 0); tcp_abort(p); close(fd); fd = -1; break; }
        if (tcp_write(sp, b, (u16_t)r, TCP_WRITE_FLAG_COPY)) { fprintf(stderr, "write\n"); exit(3); } tcp_output(sp);
    }
}
static int sink(void *c, const uint8_t *d, uint32_t n) { *(uint32_t *)c += n; return fwrite(d, 1, n, stdout) != n; }
int main(int c, char **v)
{
    uint32_t got = 0; ip_addr_t lo; IP_ADDR4(&lo, 127, 0, 0, 1); cut_at = c > 2 ? atoi(v[2]) : 0;
    lwip_init(); struct tcp_pcb *l = tcp_new(); tcp_bind(l, IP_ANY_TYPE, 443); l = tcp_listen(l); tcp_accept(l, s_acc);
    int r = bm_https_start(v[1], 0, (uint64_t)time(0), sink, &got);
    while (r == BM_HTTPS_BUSY) {
        netif_poll_all(); sys_check_timeouts(); far_step();
        if (cb && bm_wlan_ms() > cb_t) { dns_found_callback f = cb; cb = 0; f(host, &lo, cb_a); }
        r = bm_https_step();
    }
    for (int i = 0; i < 200; i++) { netif_poll_all(); sys_check_timeouts(); far_step(); usleep(1000); }
    fflush(stdout); int n = 0; for (struct tcp_pcb *p = tcp_active_pcbs; p; p = p->next) n++;
    fprintf(stderr, "result %d, %u bytes, memory %ld, left over %ld, open connections %d\n", r, got, most, used, n);
    return r != BM_HTTPS_DONE;
}
