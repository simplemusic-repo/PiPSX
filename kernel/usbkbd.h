/* usbkbd.h -- from Pi4000: a USB keyboard without the boot protocol.
 *
 * Keyboards of the shop promise the 8-byte boot report. Those made with an
 * Arduino (Leonardo, Pro Micro: adapters for real Amiga keyboards) do not:
 * their keys come under a report ID, in the layout their HID report descriptor
 * tells. This finds the keys in there and makes the boot report of them.
 * Plain C without the kernel.
 *
 * Written from the USB HID 1.11 specification.
 * SPDX-License-Identifier: MIT */
#ifndef BM_KBD_H
#define BM_KBD_H
#include <stdint.h>

#define BM_KBD_FIELDS 6
struct bm_kfield { uint16_t at, count, first; uint8_t bits, array, low; };
struct bm_kbd {
    uint8_t ok, id, need, n;                                 /* id 0: reports without an ID byte; need: bytes a report must have */
    struct bm_kfield f[BM_KBD_FIELDS];
};

/* 1: a keyboard with letter keys found, all its keys in one report.
   but: 0, or a report ID to pass over (its keys were found already) */
static int bm_kbd_parse_but(struct bm_kbd *k, const uint8_t *d, uint32_t len, uint32_t but)
{
    static const struct bm_kbd none = { 0 };
    struct { uint8_t id; uint16_t bits; } pos[16];
    uint32_t npos = 0, page = 0, size = 0, count = 0, id = 0, low = 0, umin = 0, umax = 0, range = 0, use0 = 0, nuse = 0;
    int depth = 0, kbd = 0, keys = 0;
    *k = none;
    for (uint32_t o = 0; o < len; ) {
        uint32_t b = d[o++], n = b & 3u, v = 0;
        if (b == 0xfeu) return 0;
        if (n == 3u) n = 4u;
        if (n > len - o) return 0;
        for (uint32_t i = 0; i < n; i++) v |= (uint32_t)d[o + i] << (8u * i);
        o += n;
        switch (b & 0xfcu) {
        case 0x04: page = v; break;
        case 0x14: low = v; break;
        case 0x74: size = v; break;
        case 0x84: id = v & 0xffu; break;
        case 0x94: count = v; break;
        case 0xa4: case 0xb4: return 0;                      /* push / pop: no keyboard needs them */
        case 0x08: if (!nuse++) use0 = n == 4u ? v : (page << 16 | v); break;
        case 0x18: umin = n == 4u ? v : (page << 16 | v); range |= 1u; break;
        case 0x28: umax = n == 4u ? v : (page << 16 | v); range |= 2u; break;
        case 0xa0:
            depth++;
            if (!kbd && v == 1u && nuse && use0 == 0x10006u) kbd = depth;
            nuse = range = 0; break;
        case 0xc0:
            if (kbd == depth) kbd = 0;
            if (depth) depth--;
            nuse = range = 0; break;
        case 0x80: {
            uint32_t p = 0;
            while (p < npos && pos[p].id != id) p++;
            if (p == npos) {
                if (npos == 16u) return 0;
                pos[npos].id = (uint8_t)id; pos[npos++].bits = id ? 8u : 0u;
            }
            if (size > 32u || count > 512u || pos[p].bits + size * count > 4096u) return 0;
            uint32_t end = pos[p].bits + size * count;
            const int array = !(v & 2u);
            if (kbd && !(but && id == but) && !(v & 1u) && size && count && range == 3u && umin >> 16 == 7u && umax >= umin &&
                (array ? size == 8u && low < 256u : size == 1u) && end <= 512u && k->n < BM_KBD_FIELDS && (!k->n || k->id == id)) {
                struct bm_kfield *f = &k->f[k->n++];
                k->id = (uint8_t)id;
                f->at = (uint16_t)pos[p].bits; f->bits = (uint8_t)size; f->array = (uint8_t)array; f->low = (uint8_t)low;
                f->count = (uint16_t)(!array && count > umax - umin + 1u ? umax - umin + 1u : count);
                f->first = (uint16_t)umin;
                if ((end + 7u) / 8u > k->need) k->need = (uint8_t)((end + 7u) / 8u);
                if ((umin & 0xffffu) <= 4u && (umax & 0xffffu) >= 0x1du) keys = 1;       /* A to Z */
            }
            pos[p].bits = (uint16_t)end;
            nuse = range = 0; break; }
        case 0x90: case 0xb0: nuse = range = 0; break;
        }
    }
    k->ok = (uint8_t)keys;
    return k->ok;
}
static int bm_kbd_parse(struct bm_kbd *k, const uint8_t *d, uint32_t len) { return bm_kbd_parse_but(k, d, len, 0); }

/* 1: r was a report of the keys, o is the boot report */
static int bm_kbd_read(const struct bm_kbd *k, const uint8_t *r, uint32_t n, uint8_t o[8])
{
    if (!k->ok || n < k->need || (k->id && r[0] != k->id)) return 0;
    uint32_t held = 2;
    for (int i = 0; i < 8; i++) o[i] = 0;
    for (uint32_t j = 0; j < k->n; j++) {
        const struct bm_kfield *f = &k->f[j];
        for (uint32_t i = 0; i < f->count; i++) {
            uint32_t at = f->at + i * f->bits, u;
            if (f->array) {
                uint32_t v = (uint32_t)(r[at >> 3] | (at & 7u ? r[(at >> 3) + 1u] << 8 : 0)) >> (at & 7u) & 0xffu;
                if (v < f->low) continue;
                u = f->first + v - f->low;
            } else {
                if (!(r[at >> 3] >> (at & 7u) & 1u)) continue;
                u = f->first + i;
                if (u < 4u) continue;                        /* no keys: "too many keys" and other errors */
            }
            if (u >= 0xe0u && u <= 0xe7u) o[0] |= (uint8_t)(1u << (u - 0xe0u));
            else if (u && u < 0xe0u && held < 8u) o[held++] = (uint8_t)u;
        }
    }
    return 1;
}

/* A keyboard that promises the boot protocol and does not keep to it (issue
   #82, 8BitDo's wireless receiver 2dc8:5201): asked for boot reports it goes
   on with its own, longer ones under a report ID. A boot report has 8 bytes,
   so only longer ones are looked at, and only under an ID of the descriptor.
   A keyboard that pads its boot reports gives itself away: the first byte is
   0 as soon as no Ctrl, Shift or Alt is held, which an ID never is. */
struct bm_kbd_wide { struct bm_kbd k[2]; uint8_t bitdo, off; };
__attribute__((unused)) static void bm_kbd_wide_init(struct bm_kbd_wide *w, const uint8_t *d, uint32_t len, uint32_t vid)
{
    static const struct bm_kbd_wide none = { 0 };
    *w = none;
    if (d && len && bm_kbd_parse(&w->k[0], d, len) && w->k[0].id) bm_kbd_parse_but(&w->k[1], d, len, w->k[0].id);
    for (int i = 0; i < 2; i++) if (!w->k[i].id) w->k[i].ok = 0;
    /* 8BitDo without a usable descriptor: the layout its log shows. ID 12, the modifiers, a bit for every key from 0 on */
    w->bitdo = vid == 0x2dc8u && !(w->k[0].ok && w->k[0].id == 12u) && !(w->k[1].ok && w->k[1].id == 12u);
}
/* 1: o is the boot report. 0: take r as it is */
__attribute__((unused)) static int bm_kbd_wide_read(struct bm_kbd_wide *w, const uint8_t *r, uint32_t n, uint8_t o[8])
{
    if (w->off || n <= 8u) return 0;
    if (!r[0]) { w->off = 1; return 0; }
    for (int i = 0; i < 2; i++) if (bm_kbd_read(&w->k[i], r, n, o)) return 1;
    if (w->bitdo && r[0] == 12u) {
        struct bm_kbd k = { 1, 12, 9, 2, { { 8, 8, 0xe0, 1, 0, 0 }, { 16, 0, 0, 1, 0, 0 } } };
        k.f[1].count = (uint16_t)(n - 2u > 28u ? 224u : (n - 2u) * 8u);
        return bm_kbd_read(&k, r, n, o);
    }
    return 0;
}
#endif
