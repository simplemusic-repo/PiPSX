/* https.c -- from Pi4000: a file from GitHub over HTTPS, for the update in
 * the menu (update.c).
 *
 * TLS 1.2 by Mbed TLS 3.6 (mbedtls, client only), TCP and names by lwIP.
 * The server has to prove who it is: its certificate must lead to one of the
 * authorities in roots.bin (Mozilla's list, tools/make-roots.py), carry the
 * right name and be valid today. Only GitHub's own hosts are talked to, also
 * after a redirect. No cookies, no login, nothing about the Pi or its user is
 * sent: the request holds the file's address and the word "PiPSX".
 *
 * Runs in the main loop on core 0 (bm_upd_service).
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <time.h>
#include "https.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/x509_crt.h"

#ifdef BM_HTTPS_HOST_TEST
void kprintf(const char *fmt, ...);
#else
void kprintf(const char *format, ...);
#endif

#define URL_MAX   4096
#define IDLE_MS   20000u                 /* nothing for so long: the connection is dead */

extern uint32_t bm_wlan_ms(void);

/* ---- the wire: lwIP, or sockets in the PC test ------------------------------- */

int  bm_wire_open(const char *host, uint16_t port);   /* 0 ok */
int  bm_wire_state(void);                             /* 0 connecting, 1 open, -1 broken */
int  bm_wire_send(const uint8_t *d, uint32_t n);      /* bytes taken, 0: not now, -1 */
int  bm_wire_recv(uint8_t *d, uint32_t n);            /* bytes, 0: nothing yet, -1: the other side closed */
void bm_wire_close(void);

#ifndef BM_HTTPS_HOST_TEST
#undef BYTE_ORDER                        /* time.h has its own; lwIP's cc.h says it again */
#undef BIG_ENDIAN
#undef LITTLE_ENDIAN
#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"

static struct tcp_pcb *w_pcb;
static struct pbuf *w_in;
static uint32_t w_off;                   /* of w_in, taken already */
static int w_state, w_fin;
static uint16_t w_port;
static uint32_t w_gen;                   /* a late answer of the name server belongs to an older try */

static err_t w_connected(void *a, struct tcp_pcb *p, err_t e) { (void)a; (void)p; w_state = e == ERR_OK ? 1 : -1; return ERR_OK; }
static void w_err(void *a, err_t e) { (void)a; (void)e; w_pcb = 0; w_state = -1; }
static err_t w_recv(void *a, struct tcp_pcb *p, struct pbuf *b, err_t e)
{
    (void)a; (void)p; (void)e;
    if (!b) { w_fin = 1; return ERR_OK; }
    if (w_in) pbuf_cat(w_in, b); else { w_in = b; w_off = 0; }
    return ERR_OK;
}
static void w_go(const ip_addr_t *ip)
{
    w_pcb = tcp_new();
    if (!w_pcb) { w_state = -1; return; }
    tcp_arg(w_pcb, 0);
    tcp_recv(w_pcb, w_recv);
    tcp_err(w_pcb, w_err);
    if (tcp_connect(w_pcb, ip, w_port, w_connected) != ERR_OK) { tcp_abort(w_pcb); w_pcb = 0; w_state = -1; }
}
static void w_found(const char *name, const ip_addr_t *ip, void *a)
{
    (void)name;
    if ((uint32_t)(uintptr_t)a != w_gen || w_state || w_pcb) return;
    if (ip) w_go(ip); else w_state = -1;
}
int bm_wire_open(const char *host, uint16_t port)
{
    ip_addr_t ip;
    bm_wire_close();
    w_port = port; w_state = 0; w_fin = 0; w_gen++;
    err_t e = dns_gethostbyname(host, &ip, w_found, (void *)(uintptr_t)w_gen);
    if (e == ERR_OK) w_go(&ip);
    else if (e != ERR_INPROGRESS) w_state = -1;
    return w_state < 0 ? -1 : 0;
}
int bm_wire_state(void) { return w_state; }
int bm_wire_send(const uint8_t *d, uint32_t n)
{
    if (!w_pcb || w_state != 1) return -1;
    uint32_t room = tcp_sndbuf(w_pcb);
    if (n > room) n = room;
    if (n > 4096u) n = 4096u;
    if (!n) return 0;
    if (tcp_write(w_pcb, d, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) return 0;
    tcp_output(w_pcb);
    return (int)n;
}
int bm_wire_recv(uint8_t *d, uint32_t n)
{
    uint32_t got = 0;
    while (got < n && w_in) {
        uint32_t k = w_in->len - w_off;
        if (k > n - got) k = n - got;
        memcpy(d + got, (const uint8_t *)w_in->payload + w_off, k);
        got += k; w_off += k;
        if (w_off == w_in->len) {
            struct pbuf *nx = w_in->next;
            if (nx) pbuf_ref(nx);
            pbuf_free(w_in);
            w_in = nx; w_off = 0;
        }
    }
    if (got) { if (w_pcb) tcp_recved(w_pcb, (u16_t)got); return (int)got; }
    return w_fin || w_state < 0 ? -1 : 0;
}
void bm_wire_close(void)
{
    w_gen++;
    if (w_pcb) {
        tcp_arg(w_pcb, 0); tcp_recv(w_pcb, 0); tcp_err(w_pcb, 0);
        if (tcp_close(w_pcb) != ERR_OK) tcp_abort(w_pcb);
        w_pcb = 0;
    }
    if (w_in) { pbuf_free(w_in); w_in = 0; }
    w_state = -1; w_off = 0;
}
#endif

/* ---- what Mbed TLS asks for --------------------------------------------------- */

static int64_t s_now;                    /* UTC at s_ms */
static uint32_t s_ms;
int64_t bm_tls_time(int64_t *t)
{
    int64_t v = s_now + (uint32_t)(bm_wlan_ms() - s_ms) / 1000u;
    if (t) *t = v;
    return v;
}
mbedtls_ms_time_t mbedtls_ms_time(void) { return bm_wlan_ms(); }
void mbedtls_platform_zeroize(void *b, size_t n) { volatile uint8_t *p = b; while (n--) *p++ = 0; }
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *o)
{
    int64_t d = *tt / 86400, s = *tt % 86400;
    memset(o, 0, sizeof *o);
    o->tm_hour = (int)(s / 3600); o->tm_min = (int)(s / 60 % 60); o->tm_sec = (int)(s % 60);
    d += 719468;                                        /* days since 1 March of the year 0 */
    int64_t era = d / 146097, doe = d % 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    o->tm_mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    o->tm_mon = (int)(mp < 10 ? mp + 2 : mp - 10);
    o->tm_year = (int)(yoe + era * 400 + (mp >= 10) - 1900);
    return o;
}

/* Chance: how long memory takes while three other cores use it as well,
   measured with the finest clock there is, over and over. The entropy pool
   (SHA-512) takes far more of these numbers than it needs. */
int mbedtls_hardware_poll(void *ctx, unsigned char *out, size_t len, size_t *olen)
{
    static volatile uint32_t mem[4096];
    static uint32_t x = 1;
    (void)ctx;
    for (size_t i = 0; i < len; i++) {
        uint32_t v = 0;
        for (int k = 0; k < 32; k++) {
            uint64_t c = 0;
#ifdef __aarch64__
            __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(c));
#else
            c = (uint64_t)__builtin_ia32_rdtsc();
#endif
            x = x * 1664525u + (uint32_t)c + 1013904223u;
            mem[x >> 20] += (uint32_t)c;
            v = (v << 5 | v >> 27) ^ (uint32_t)c ^ mem[(x >> 8) & 4095u];
        }
        out[i] = (unsigned char)(v ^ v >> 8 ^ v >> 16 ^ v >> 24);
    }
    *olen = len;
    return 0;
}

/* the authorities: only the one a certificate names as its issuer is unpacked */
#ifdef BM_HTTPS_HOST_TEST
extern const uint8_t bm_roots[];
#else
__asm__(".section .rodata\n.balign 8\n.global bm_roots\nbm_roots:\n.incbin \"" BM_ROOTS_FILE "\"\n.previous\n");
extern const uint8_t bm_roots[];
#endif
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static int roots_for(void *ctx, const mbedtls_x509_crt *child, mbedtls_x509_crt **out)
{
    (void)ctx;
    *out = NULL;
    const uint8_t *p = bm_roots;
    if (memcmp(p, "P4RT", 4)) return 0;
    uint32_t n = be16(p + 4);
    p += 6;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t l = be16(p), so = be16(p + 2), sl = be16(p + 4);
        const uint8_t *d = p + 6;
        p = d + l;
        if (sl != child->issuer_raw.len || memcmp(d + so, child->issuer_raw.p, sl)) continue;
        mbedtls_x509_crt *c = *out;
        if (!c) {
            c = mbedtls_calloc(1, sizeof *c);
            if (!c) return MBEDTLS_ERR_X509_ALLOC_FAILED;
            mbedtls_x509_crt_init(c);
            *out = c;
        }
        mbedtls_x509_crt_parse_der_nocopy(c, d, l);
    }
    return 0;
}

/* ---- one transfer ------------------------------------------------------------- */

enum { S_OFF, S_CONNECT, S_SHAKE, S_ASK, S_HEAD, S_BODY };
enum { B_PLAIN, B_SIZE, B_CHUNK, B_CRLF, B_TRAILER };

typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context rnd;
    int tls;                             /* those four are set up */
    char url[URL_MAX], host[128], next[URL_MAX];
    char req[URL_MAX + 512]; uint32_t req_n, req_at;
    char line[URL_MAX + 64]; uint32_t line_n;
    uint8_t buf[16384];
    int first;                           /* the status line is still to come */
    int status, hops, chunked, body, resumed, has_len;
    uint64_t left, chunk;                /* of the body, of the piece */
    uint32_t total, from;
    bm_https_sink sink; void *ctx;
} job_t;

static job_t *j;
static int state;
static uint32_t alive;                   /* when something last happened */

static int wire_tx(void *c, const unsigned char *d, size_t n)
{
    (void)c;
    int r = bm_wire_send(d, (uint32_t)n);
    if (r > 0) alive = bm_wlan_ms();
    return r > 0 ? r : r == 0 ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_CONN_EOF;
}
static int wire_rx(void *c, unsigned char *d, size_t n)
{
    (void)c;
    int r = bm_wire_recv(d, (uint32_t)n);
    if (r > 0) alive = bm_wlan_ms();
    return r > 0 ? r : r == 0 ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_CONN_EOF;
}

static void tls_end(void)
{
    if (j && j->tls) {
        mbedtls_ssl_free(&j->ssl);
        mbedtls_ssl_config_free(&j->conf);
        mbedtls_ctr_drbg_free(&j->rnd);
        mbedtls_entropy_free(&j->ent);
        j->tls = 0;
    }
    bm_wire_close();
}
void bm_https_stop(void)
{
    if (!j) return;
    tls_end();
    mbedtls_free(j);
    j = NULL;
    state = S_OFF;
}
static uint32_t k_total; static int k_resumed, k_status;     /* stay readable after the end */
uint32_t bm_https_total(void)   { return k_total; }
int      bm_https_resumed(void) { return k_resumed; }
int      bm_https_status(void)  { return k_status; }
static int end(int rc) { bm_https_stop(); return rc; }

static int host_ok(const char *h)
{
    static const char tail[] = ".githubusercontent.com";
    size_t n = strlen(h), t = sizeof tail - 1;
    if (!strcmp(h, "github.com") || !strcmp(h, "api.github.com")) return 1;
    return n > t && !strcmp(h + n - t, tail);
}
static void put(const char *s) { while (*s && j->req_n < sizeof j->req - 1) j->req[j->req_n++] = *s++; }
static void put_num(uint32_t v)
{
    char t[12]; int n = 11;
    t[n] = 0;
    do t[--n] = (char)('0' + v % 10); while (v /= 10);
    put(t + n);
}

static int go_to(const char *url)
{
    static const char pre[] = "https://";
    size_t n = strlen(url), h = 0;
    if (n >= URL_MAX || strncmp(url, pre, 8)) return BM_HTTPS_E_HTTP;
    if (url != j->url) memcpy(j->url, url, n + 1);
    for (const char *s = j->url; *s; s++) if (*s <= ' ' || *s > '~') return BM_HTTPS_E_HTTP;
    const char *s = j->url + 8;
    while (*s && *s != '/' && h < sizeof j->host - 1) j->host[h++] = *s++;
    j->host[h] = 0;
    if (*s != '/' || !host_ok(j->host)) { kprintf("[UPDATE] not a GitHub address: %s\n", j->host); return BM_HTTPS_E_HTTP; }
    j->req_n = j->req_at = 0;
    put("GET "); put(s); put(" HTTP/1.1\r\nHost: "); put(j->host);
    put("\r\nUser-Agent: PiPSX\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n");
    if (j->from) { put("Range: bytes="); put_num(j->from); put("-\r\n"); }
    put("\r\n");

    tls_end();
    mbedtls_ssl_init(&j->ssl);
    mbedtls_ssl_config_init(&j->conf);
    mbedtls_entropy_init(&j->ent);
    mbedtls_ctr_drbg_init(&j->rnd);
    j->tls = 1;
    if (mbedtls_ctr_drbg_seed(&j->rnd, mbedtls_entropy_func, &j->ent, (const unsigned char *)"PiPSX", 5)
        || mbedtls_ssl_config_defaults(&j->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))
        return BM_HTTPS_E_MEM;
    mbedtls_ssl_conf_authmode(&j->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_cb(&j->conf, roots_for, NULL);
    mbedtls_ssl_conf_rng(&j->conf, mbedtls_ctr_drbg_random, &j->rnd);
    if (mbedtls_ssl_setup(&j->ssl, &j->conf) || mbedtls_ssl_set_hostname(&j->ssl, j->host)) return BM_HTTPS_E_MEM;
    mbedtls_ssl_set_bio(&j->ssl, NULL, wire_tx, wire_rx, NULL);

    j->first = 1; j->line_n = 0; j->chunked = j->has_len = 0; j->left = 0; j->body = B_PLAIN; j->next[0] = 0;
    alive = bm_wlan_ms();
    if (bm_wire_open(j->host, 443)) return BM_HTTPS_E_NET;
    state = S_CONNECT;
    return BM_HTTPS_BUSY;
}

int bm_https_start(const char *url, uint32_t from, uint64_t now, bm_https_sink sink, void *ctx)
{
    bm_https_stop();
    k_total = 0; k_resumed = k_status = 0;
    j = mbedtls_calloc(1, sizeof *j);
    if (!j) return BM_HTTPS_E_MEM;
    s_now = (int64_t)now; s_ms = bm_wlan_ms();
    j->sink = sink; j->ctx = ctx; j->from = from;
    int r = go_to(url);
    return r ? end(r) : r;
}

/* the value of a header line, or NULL when it is another one */
static const char *header(const char *l, const char *name)
{
    for (; *name; l++, name++) if ((*l >= 'A' && *l <= 'Z' ? *l + 32 : *l) != *name) return NULL;
    if (*l++ != ':') return NULL;
    while (*l == ' ' || *l == '\t') l++;
    return l;
}
static int number(const char *s, uint64_t *v)
{
    if (*s < '0' || *s > '9') return 0;
    for (*v = 0; *s >= '0' && *s <= '9'; s++) { if (*v > 1ull << 40) return 0; *v = *v * 10 + (uint64_t)(*s - '0'); }
    return 1;
}

/* a whole header line. 1: that was the empty one, the body follows */
static int head_line(char *l)
{
    const char *v;
    uint64_t n;
    if (j->first) {
        if (strncmp(l, "HTTP/1.", 7) || l[8] != ' ' || !number(l + 9, &n)) return BM_HTTPS_E_HTTP;
        j->status = k_status = (int)n;
        j->first = 0;
        return 0;
    }
    if (!*l) return 1;
    if ((v = header(l, "content-length"))) { if (!number(v, &j->left)) return BM_HTTPS_E_HTTP; j->has_len = 1; }
    else if ((v = header(l, "transfer-encoding"))) j->chunked = strstr(v, "chunked") != NULL;
    else if ((v = header(l, "content-range"))) {        /* bytes 100-199/200 */
        if (!strncmp(v, "bytes ", 6) && number(v + 6, &n) && n == j->from) {
            const char *s = strstr(v, "/");
            if (s && number(s + 1, &n) && n < 0xffffffffu) { j->resumed = 1; j->total = (uint32_t)n; }
        }
    } else if ((v = header(l, "location"))) {
        size_t k = strlen(v);
        if (k >= URL_MAX) return BM_HTTPS_E_HTTP;
        memcpy(j->next, v, k + 1);
    }
    return 0;
}

/* the bytes of the answer. 0 go on, 1 all of it is there, <0 error */
static int eat(const uint8_t *d, uint32_t n)
{
    while (n) {
        if (state == S_HEAD || j->body == B_SIZE || j->body == B_CRLF || j->body == B_TRAILER) {      /* lines */
            char c = (char)*d++; n--;
            if (c == '\r') continue;
            if (c != '\n') {                            /* one too long is cut: none that matters is */
                if (j->line_n < sizeof j->line - 1) j->line[j->line_n++] = c;
                continue;
            }
            j->line[j->line_n] = 0;
            j->line_n = 0;
            if (state == S_HEAD) {
                int r = head_line(j->line);
                if (r < 0) return r;
                if (!r) continue;
                if (j->status == 301 || j->status == 302 || j->status == 303 || j->status == 307 || j->status == 308) {
                    if (!j->next[0] || ++j->hops > 5) return BM_HTTPS_E_HTTP;
                    r = go_to(j->next);
                    return r ? r : 2;
                }
                if (j->status == 206 ? !j->resumed : j->status != 200) return BM_HTTPS_E_HTTP;
                if (!j->resumed && j->has_len && j->left < 0xffffffffu) j->total = (uint32_t)j->left;
                k_total = j->total; k_resumed = j->resumed;
                state = S_BODY;
                j->body = j->chunked ? B_SIZE : B_PLAIN;
                if (!j->chunked && j->has_len && !j->left) return 1;
            } else if (j->body == B_SIZE) {
                uint64_t v = 0; int k = 0;
                for (const char *s = j->line; ; s++, k++) {
                    int h = *s >= '0' && *s <= '9' ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'f' ? (*s | 32) - 'a' + 10 : -1;
                    if (h < 0) break;
                    v = v << 4 | (uint64_t)h;
                    if (k > 8) return BM_HTTPS_E_HTTP;
                }
                if (!k) return BM_HTTPS_E_HTTP;
                j->chunk = v;
                j->body = v ? B_CHUNK : B_TRAILER;
            } else if (j->body == B_CRLF) {
                j->body = B_SIZE;
            } else if (!j->line[0]) return 1;           /* the end of a chunked body */
            continue;
        }
        uint32_t k = n;
        if (j->body == B_CHUNK) { if (k > j->chunk) k = (uint32_t)j->chunk; }
        else if (j->has_len && k > j->left) k = (uint32_t)j->left;
        if (j->sink(j->ctx, d, k)) return BM_HTTPS_E_SINK;
        d += k; n -= k;
        if (j->body == B_CHUNK) { j->chunk -= k; if (!j->chunk) j->body = B_CRLF; }
        else if (j->has_len) { j->left -= k; if (!j->left) return 1; }
    }
    return 0;
}

int bm_https_step(void)
{
    if (!j) return BM_HTTPS_E_NET;
    if (bm_wlan_ms() - alive > IDLE_MS) { kprintf("[UPDATE] %s: no answer (step %d)\n", j->host, state); return end(BM_HTTPS_E_NET); }
    if (state == S_CONNECT) {
        int s = bm_wire_state();
        if (s < 0) { kprintf("[UPDATE] %s: no connection\n", j->host); return end(BM_HTTPS_E_NET); }
        if (!s) return BM_HTTPS_BUSY;
        state = S_SHAKE;
    }
    if (state == S_SHAKE) {
        int r = mbedtls_ssl_handshake_step(&j->ssl);          /* one step a round: the other work goes on in between */
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return BM_HTTPS_BUSY;
        if (r) {
            uint32_t v = mbedtls_ssl_get_verify_result(&j->ssl);
            kprintf("[UPDATE] %s: no safe connection (-0x%04x, certificate %08x)\n", j->host, (unsigned)-r, v);
            if (r == MBEDTLS_ERR_SSL_CONN_EOF) return end(BM_HTTPS_E_NET);
            if (r == MBEDTLS_ERR_SSL_ALLOC_FAILED) return end(BM_HTTPS_E_MEM);
            if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && !(v & ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)))
                return end(BM_HTTPS_E_DATE);
            return end(BM_HTTPS_E_TLS);
        }
        if (!mbedtls_ssl_is_handshake_over(&j->ssl)) return BM_HTTPS_BUSY;
        kprintf("[UPDATE] %s: connected, %s\n", j->host, mbedtls_ssl_get_ciphersuite(&j->ssl));
        state = S_ASK;
    }
    if (state == S_ASK) {
        while (j->req_at < j->req_n) {
            int r = mbedtls_ssl_write(&j->ssl, (const uint8_t *)j->req + j->req_at, j->req_n - j->req_at);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return BM_HTTPS_BUSY;
            if (r <= 0) return end(BM_HTTPS_E_NET);
            j->req_at += (uint32_t)r;
        }
        state = S_HEAD;
    }
    for (int k = 0; k < 4; k++) {                             /* up to 64 KB a round */
        int r = mbedtls_ssl_read(&j->ssl, j->buf, sizeof j->buf);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return BM_HTTPS_BUSY;
        if (r <= 0) {                                         /* closed: fine only when the length was not known */
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY && state == S_BODY && j->body == B_PLAIN && !j->has_len) return end(BM_HTTPS_DONE);
            kprintf("[UPDATE] %s: broken off (-0x%04x)\n", j->host, (unsigned)-r);
            return end(r == MBEDTLS_ERR_SSL_INVALID_MAC ? BM_HTTPS_E_TLS : BM_HTTPS_E_NET);
        }
        r = eat(j->buf, (uint32_t)r);
        if (r == 2) return BM_HTTPS_BUSY;                     /* on to another address */
        if (r) return end(r == 1 ? BM_HTTPS_DONE : r);
    }
    return BM_HTTPS_BUSY;
}
