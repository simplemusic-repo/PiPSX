/* btpad.h -- from Pi4000: Bluetooth controllers that say
 * themselves what is where in their reports, by the HID report descriptor
 * (asked for over SDP, bluetooth.c). Until v1.79 everything that was not a Switch
 * controller was read as a PS4's: an Xbox or an 8BitDo controller in its
 * X-input or D-input mode then steered with the noise of its stick.
 * No hardware in here: tests/test_v180_btpad.c. SPDX-License-Identifier: MIT */
#ifndef BTPAD_H
#define BTPAD_H
#include <stdint.h>
#include <string.h>

struct btp_field { uint8_t id, size; uint16_t at; int32_t lo, hi; };      /* size 0: not there */
struct btpad {
    int ok;                              /* 1: usable, 2: laid out as a PS4's - bluetooth.c reads those itself */
    struct btp_field x, y, rx, ry, hat, l2, r2, home, sel;
    struct { uint8_t id; uint16_t at; } b[20];  /* button usages 1-20; id 0xff: not there */
    int nb;                              /* the highest of them */
    uint8_t name[20];                    /* what it is: bluetooth.c's number (1 south ... 13 home), 0 nothing */
    int ids;                             /* it uses report ids */
    /* what is held, by report */
    uint32_t held; int8_t dx, dy, hx, hy;
    int sx[4];                           /* PiPSX: the sticks, left x y, right x y, -32768 to 32767 */
};

static inline int32_t btp_get(const uint8_t *d, unsigned n, const struct btp_field *f)
{
    if (!f->size || (unsigned)(f->at + f->size + 7) / 8 > n) return f->lo;
    uint32_t v = 0;
    for (unsigned i = 0; i < f->size; i++) v |= (uint32_t)(d[(f->at + i) >> 3] >> ((f->at + i) & 7) & 1) << i;
    if (f->lo < 0 && f->size < 32 && (v >> (f->size - 1) & 1)) v |= ~0u << f->size;
    return (int32_t)v;
}

/* the names of the buttons, by how many there are: the Xbox order of Windows
   (10), Android's with its two gaps (13 and more), else simply counted.
   8BitDo has A on the right, as Nintendo, and counts it first all the same. */
static inline void btp_names(struct btpad *p, int nintendo)
{
    static const uint8_t win[10] = { 1, 2, 3, 4, 5, 6, 9, 10, 11, 12 };
    static const uint8_t android[15] = { 1, 2, 0, 3, 4, 0, 5, 6, 7, 8, 9, 10, 13, 11, 12 };
    memset(p->name, 0, sizeof p->name);
    int kind = p->nb == 10 ? 1 : p->nb >= 14 ? 2 : 0;
    for (int i = 0; i < p->nb && i < 20; i++)
        p->name[i] = kind == 1 ? win[i] : kind == 2 ? (i < 15 ? android[i] : 0) : i < 13 ? (uint8_t)(i + 1) : 0;
    if (kind == 2 && nintendo) {         /* its D-input mode: A east, B south, home, X north, Y west */
        static const uint8_t n[5] = { 2, 1, 13, 4, 3 };
        memcpy(p->name, n, 5);
    }
}

static inline int btp_parse(struct btpad *p, const uint8_t *d, unsigned n, int nintendo)
{
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 20; i++) p->b[i].id = 0xff;
    struct glob { uint32_t page, size, count; int32_t lo, hi; uint8_t id; } g = { 0 }, st[4];
    int sp = 0, nu = 0, nids = 0;
    uint32_t us[32], umin = 0, umax = 0; int range = 0;
    struct btp_field z = { 0 }, rz = { 0 }, rx = { 0 }, ry = { 0 };
    struct { uint8_t id; uint16_t at; } pos[16];
    pos[0].id = 0; pos[0].at = 0; nids = 1;
    for (unsigned o = 0; o < n; ) {
        unsigned c = d[o], len = c & 3u;
        if (len == 3) len = 4;
        if (c == 0xfe) { if (o + 1 >= n) break; o += 3u + d[o + 1]; continue; }
        if (o + 1 + len > n) break;
        uint32_t v = 0;
        for (unsigned i = 0; i < len; i++) v |= (uint32_t)d[o + 1 + i] << 8 * i;
        int32_t s = len == 1 ? (int8_t)v : len == 2 ? (int16_t)v : (int32_t)v;
        o += 1 + len;
        switch (c & 0xfc) {
        case 0x04: g.page = v; break;
        case 0x14: g.lo = s; break;
        case 0x24: g.hi = g.lo < 0 ? s : (int32_t)v; break;
        case 0x74: g.size = v; break;
        case 0x94: g.count = v; break;
        case 0x84: g.id = (uint8_t)v; p->ids = 1; break;
        case 0xa4: if (sp < 4) st[sp++] = g; break;
        case 0xb4: if (sp) g = st[--sp]; break;
        case 0x08: if (nu < 32) us[nu++] = len == 4 ? v : g.page << 16 | v; break;
        case 0x18: umin = len == 4 ? v : g.page << 16 | v; range |= 1; break;
        case 0x28: umax = len == 4 ? v : g.page << 16 | v; range |= 2; break;
        case 0x80: {                     /* input */
            int k = 0;
            while (k < nids && pos[k].id != g.id) k++;
            if (k == nids) { if (nids == 16) return 0; pos[nids].id = g.id; pos[nids++].at = 0; }
            if (g.size > 32 || g.count > 2048) return 0;
            if (!(v & 1) && (v & 2))     /* data, one field each */
                for (uint32_t i = 0; i < g.count; i++) {
                    uint32_t u = range == 3 ? (umin + i <= umax ? umin + i : 0) : nu ? us[i < (uint32_t)nu ? i : (uint32_t)nu - 1] : 0;
                    struct btp_field f = { g.id, (uint8_t)g.size, (uint16_t)(pos[k].at + i * g.size), g.lo, g.hi };
                    if (f.hi <= f.lo) f.hi = g.size < 31 ? (int32_t)((1u << g.size) - 1u) : 0x7fffffff;
#define TAKE(w) do { if (!(w).size) (w) = f; } while (0)
                    if (u == 0x10030) TAKE(p->x); else if (u == 0x10031) TAKE(p->y);
                    else if (u == 0x10032) TAKE(z); else if (u == 0x10035) TAKE(rz);
                    else if (u == 0x10033) TAKE(rx); else if (u == 0x10034) TAKE(ry);
                    else if (u == 0x10039) TAKE(p->hat);
                    else if (u == 0x200c5) TAKE(p->l2); else if (u == 0x200c4) TAKE(p->r2);      /* brake, accelerator */
                    else if (u == 0x10085 || u == 0xc0223) TAKE(p->home);                        /* on Xbox controllers a report of its own */
                    else if (u == 0xc0224) TAKE(p->sel);                                         /* an older Xbox One S: "back" */
                    else if (u > 0x90000 && u <= 0x90014 && g.size == 1 && p->b[u - 0x90001].id == 0xff) {
                        int j = (int)(u - 0x90001);
                        p->b[j].id = g.id; p->b[j].at = f.at;
                        if (j + 1 > p->nb) p->nb = j + 1;
                    }
#undef TAKE
                }
            pos[k].at = (uint16_t)(pos[k].at + g.size * g.count);
        } /* fall through */
        case 0x90: case 0xb0: case 0xa0: case 0xc0: nu = 0; range = 0; umin = umax = 0; break;
        }
    }
    if (!p->x.size || !p->y.size || p->nb < 2) return 0;
    if (rx.size && ry.size && z.size && rz.size && !p->l2.size && !p->r2.size && p->nb == 10) { p->l2 = z; p->r2 = rz; z.size = rz.size = 0; }   /* the right stick is Rx, Ry: these are the triggers */
    if (rx.size && ry.size && (p->l2.size || !(z.size && rz.size))) { p->rx = rx; p->ry = ry; }
    else if (z.size && rz.size) { p->rx = z; p->ry = rz; if (rx.size && ry.size && !p->l2.size && !p->r2.size) { p->l2 = rx; p->r2 = ry; } }
    p->ok = 1;
    if (p->x.id == 1 && p->x.at == 0 && p->x.size == 8 && p->y.at == 8 && p->hat.id == 1 && p->hat.at == 32 && p->hat.size == 4 &&
        p->nb == 14 && p->b[0].id == 1 && p->b[0].at == 36) p->ok = 2;
    btp_names(p, nintendo);
    return p->ok;
}

/* a report (its id, and what follows it): 1 when it was one of the controller's
   own; *raw: buttons in bluetooth.c's order, *dir: 1 left, 2 right, 4 up, 8 down */
static inline int btp_read(struct btpad *p, uint8_t id, const uint8_t *d, unsigned n, uint32_t *raw, int *dir)
{
    if (!p->ids) id = 0;
    int mine = 0;
#define HERE(f) ((f).size && (f).id == id && (unsigned)((f).at + (f).size + 7) / 8 <= n)
    for (int k = 0; k < 2; k++) {
        const struct btp_field *f = k ? &p->y : &p->x;
        if (!HERE(*f)) continue;
        int64_t v = btp_get(d, n, f), w = (int64_t)f->hi - f->lo;
        if (v < f->lo) v = f->lo;
        if (v > f->hi) v = f->hi;
        int8_t s = v < f->lo + w / 4 ? -1 : v > f->hi - w / 4 ? 1 : 0;
        if (k) p->dy = s; else p->dx = s;
        mine = 1;
        if (p->hat.size) p->sx[k] = (int)((v - f->lo) * 65535 / w) - 32768;
    }
    for (int k = 0; k < 2; k++) {
        const struct btp_field *f = k ? &p->ry : &p->rx;
        if (!HERE(*f)) continue;
        int64_t v = btp_get(d, n, f);
        if (v < f->lo) v = f->lo;
        if (v > f->hi) v = f->hi;
        p->sx[2 + k] = (int)((v - f->lo) * 65535 / ((int64_t)f->hi - f->lo)) - 32768;
        mine = 1;
    }
    if (HERE(p->hat)) {
        static const int8_t hx[8] = { 0, 1, 1, 1, 0, -1, -1, -1 }, hy[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
        int32_t v = btp_get(d, n, &p->hat) - p->hat.lo;
        p->hx = v >= 0 && v < 8 ? hx[v] : 0; p->hy = v >= 0 && v < 8 ? hy[v] : 0;
        mine = 1;
    }
    for (int i = 0; i < p->nb; i++) if (p->b[i].id == id && p->b[i].at / 8u < n) {
        uint32_t m = 1u << i;
        if (d[p->b[i].at >> 3] >> (p->b[i].at & 7) & 1) p->held |= m; else p->held &= ~m;
        mine = 1;
    }
    const struct btp_field *e[4] = { &p->l2, &p->r2, &p->home, &p->sel };
    for (int i = 0; i < 4; i++) if (HERE(*e[i])) {
        int on = i >= 2 ? btp_get(d, n, e[i]) != 0 : btp_get(d, n, e[i]) > e[i]->lo + (e[i]->hi - e[i]->lo) / 3;
        if (on) p->held |= 1u << (24 + i); else p->held &= ~(1u << (24 + i));
        mine = 1;
    }
#undef HERE
    if (!mine) return 0;
    uint32_t r = 0;
    for (int i = 0; i < p->nb; i++) if (p->name[i] && (p->held >> i & 1)) r |= 1u << (p->name[i] - 1);
    if (p->held >> 24 & 1) r |= 1u << 6;
    if (p->held >> 25 & 1) r |= 1u << 7;
    if (p->held >> 26 & 1) r |= 1u << 12;
    if (p->held >> 27 & 1) r |= 1u << 8;
    *raw = r;
    int h = p->hat.size ? p->hx : p->dx, w = p->hat.size ? p->hy : p->dy;      /* without a cross, the stick is it */
    *dir = (h < 0 ? 1 : 0) | (h > 0 ? 2 : 0) | (w < 0 ? 4 : 0) | (w > 0 ? 8 : 0);
    return 1;
}

/* ---- SDP: what is asked, and what comes back in pieces ------------------- */
#define BTP_SDP 1400
struct btp_sdp { uint8_t buf[BTP_SDP]; unsigned n; uint8_t cont[17]; uint8_t tid; };
/* "the report descriptor of your HID service"; returns the length (at most 40) */
static inline int btp_ask(struct btp_sdp *s, uint8_t *o)
{
    static const uint8_t q[12] = { 0x35, 3, 0x19, 0x11, 0x24, 0, 200, 0x35, 3, 0x09, 0x02, 0x06 };
    int k = 5;
    o[0] = 6; o[1] = 0; o[2] = ++s->tid;
    memcpy(o + k, q, 12); k += 12;
    memcpy(o + k, s->cont, 1u + s->cont[0]); k += 1 + s->cont[0];
    o[3] = 0; o[4] = (uint8_t)(k - 5);
    return k;
}
/* an answer: 0 there is more to ask for, 1 all there, -1 no */
static inline int btp_answer(struct btp_sdp *s, const uint8_t *a, unsigned n)
{
    if (n < 8 || a[0] != 7 || a[2] != s->tid) return -1;
    unsigned c = (unsigned)a[5] << 8 | a[6];
    if (7 + c + 1 > n || s->n + c > BTP_SDP) return -1;
    memcpy(s->buf + s->n, a + 7, c); s->n += c;
    unsigned l = a[7 + c];
    if (l > 16 || 8 + c + l > n) return -1;
    if (!c && l) return -1;
    memcpy(s->cont, a + 7 + c, 1 + l);
    return l == 0;
}
/* where the descriptor is in it: type 0x22, then a string */
static inline const uint8_t *btp_desc(const struct btp_sdp *s, unsigned *n)
{
    for (unsigned i = 0; i + 4 < s->n; i++) if (s->buf[i] == 0x08 && s->buf[i + 1] == 0x22) {
        unsigned h = s->buf[i + 2] == 0x25 ? 4 : s->buf[i + 2] == 0x26 ? 5 : 0;
        if (!h) continue;
        unsigned l = h == 4 ? s->buf[i + 3] : (unsigned)s->buf[i + 3] << 8 | s->buf[i + 4];
        if (l >= 10 && i + h + l <= s->n) { *n = l; return s->buf + i + h; }
    }
    return 0;
}
#endif
