/* lecrypt.h -- from Pi4000: what pairing over Bluetooth LE
 * computes. Bluetooth Core Specification, Vol 3 Part H, 2.2: c1, s1 (the older
 * way), f4, f5, f6 (Secure Connections), ah (changing addresses); AES-CMAC
 * (RFC 4493); the curve P-256 (FIPS 186-4). Everything here has the highest
 * byte first, as in the specification; btle.h turns it round.
 * No hardware in here: tests/test_v185_lecrypt.c, with the specification's
 * examples. SPDX-License-Identifier: MIT */
#ifndef BM_LECRYPT_H
#define BM_LECRYPT_H
#include <stdint.h>
#include <string.h>
#include "net/crypto.h"

static void lc_e(const uint8_t k[16], const uint8_t in[16], uint8_t out[16]) { bm_aes_t a; bm_aes128_key(&a, k); bm_aes128_enc(&a, in, out); }

/* preq, pres: 7 bytes, highest first. it, rt: address types; ia, ra: addresses */
static void lc_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t pres[7], const uint8_t preq[7],
                  uint8_t it, const uint8_t ia[6], uint8_t rt, const uint8_t ra[6], uint8_t out[16])
{
    uint8_t p[16], t[16];
    memcpy(p, pres, 7); memcpy(p + 7, preq, 7); p[14] = rt; p[15] = it;
    for (int i = 0; i < 16; i++) t[i] = r[i] ^ p[i];
    lc_e(k, t, t);
    memset(p, 0, 4); memcpy(p + 4, ia, 6); memcpy(p + 10, ra, 6);
    for (int i = 0; i < 16; i++) t[i] ^= p[i];
    lc_e(k, t, out);
}
static void lc_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16])
{
    uint8_t t[16];
    memcpy(t, r1 + 8, 8); memcpy(t + 8, r2 + 8, 8);
    lc_e(k, t, out);
}
static void lc_ah(const uint8_t irk[16], const uint8_t r[3], uint8_t out[3])
{
    uint8_t t[16] = { 0 };
    memcpy(t + 13, r, 3);
    lc_e(irk, t, t);
    memcpy(out, t + 13, 3);
}

static void lc_cmac(const uint8_t k[16], const uint8_t *m, unsigned n, uint8_t out[16])
{
    bm_aes_t a; bm_aes128_key(&a, k);
    uint8_t s[2][16], z[16] = { 0 }, x[16] = { 0 };
    bm_aes128_enc(&a, z, z);
    for (int j = 0; j < 2; j++) {                      /* the two subkeys */
        const uint8_t *f = j ? s[0] : z;
        for (int i = 0; i < 16; i++) s[j][i] = (uint8_t)(f[i] << 1 | (i < 15 ? f[i + 1] >> 7 : 0));
        if (f[0] & 0x80) s[j][15] ^= 0x87;
    }
    unsigned b = n ? (n + 15) / 16 : 1;
    for (unsigned i = 0; i < b; i++) {
        uint8_t t[16] = { 0 };
        unsigned l = n - 16 * i > 16 ? 16 : n - 16 * i;
        memcpy(t, m + 16 * i, l);
        if (i == b - 1) { if (l < 16) t[l] = 0x80; for (int j = 0; j < 16; j++) t[j] ^= s[l < 16][j]; }
        for (int j = 0; j < 16; j++) x[j] ^= t[j];
        bm_aes128_enc(&a, x, x);
    }
    memcpy(out, x, 16);
}
static void lc_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z, uint8_t out[16])
{
    uint8_t m[65];
    memcpy(m, u, 32); memcpy(m + 32, v, 32); m[64] = z;
    lc_cmac(x, m, 65, out);
}
/* a1, a2: 7 bytes, the type and the address */
static void lc_f5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16], const uint8_t a1[7], const uint8_t a2[7],
                  uint8_t mackey[16], uint8_t ltk[16])
{
    static const uint8_t salt[16] = { 0x6c, 0x88, 0x83, 0x91, 0xaa, 0xf5, 0xa5, 0x38, 0x60, 0x37, 0x0b, 0xdb, 0x5a, 0x60, 0x83, 0xbe };
    uint8_t t[16], m[53] = { 0, 'b', 't', 'l', 'e' };
    lc_cmac(salt, w, 32, t);
    memcpy(m + 5, n1, 16); memcpy(m + 21, n2, 16); memcpy(m + 37, a1, 7); memcpy(m + 44, a2, 7); m[51] = 1; m[52] = 0;
    lc_cmac(t, m, 53, mackey);
    m[0] = 1;
    lc_cmac(t, m, 53, ltk);
}
static void lc_f6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16], const uint8_t io[3],
                  const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16])
{
    uint8_t m[65];
    memcpy(m, n1, 16); memcpy(m + 16, n2, 16); memcpy(m + 32, r, 16); memcpy(m + 48, io, 3); memcpy(m + 51, a1, 7); memcpy(m + 58, a2, 7);
    lc_cmac(w, m, 65, out);
}

/* ---- P-256: numbers modulo p in Montgomery form, lowest 64 bits first ---- */
typedef struct { uint64_t v[4]; } lc_fe;
static const lc_fe lc_p = { { 0xffffffffffffffffull, 0x00000000ffffffffull, 0, 0xffffffff00000001ull } };

static int lc_ge(const uint64_t a[4], const uint64_t b[4]) { for (int i = 3; i >= 0; i--) if (a[i] != b[i]) return a[i] > b[i]; return 1; }
static uint64_t lc_subn(uint64_t r[4], const uint64_t a[4], const uint64_t b[4])
{
    uint64_t c = 0;
    for (int i = 0; i < 4; i++) { unsigned __int128 d = (unsigned __int128)a[i] - b[i] - c; r[i] = (uint64_t)d; c = (uint64_t)(d >> 64) & 1; }
    return c;
}
static uint64_t lc_addn(uint64_t r[4], const uint64_t a[4], const uint64_t b[4])
{
    uint64_t c = 0;
    for (int i = 0; i < 4; i++) { unsigned __int128 d = (unsigned __int128)a[i] + b[i] + c; r[i] = (uint64_t)d; c = (uint64_t)(d >> 64); }
    return c;
}
static lc_fe lc_add(lc_fe a, lc_fe b) { lc_fe r; uint64_t c = lc_addn(r.v, a.v, b.v); if (c || lc_ge(r.v, lc_p.v)) lc_subn(r.v, r.v, lc_p.v); return r; }
static lc_fe lc_sub(lc_fe a, lc_fe b) { lc_fe r; if (lc_subn(r.v, a.v, b.v)) lc_addn(r.v, r.v, lc_p.v); return r; }
static lc_fe lc_mul(lc_fe a, lc_fe b)
{
    uint64_t t[6] = { 0 };
    for (int i = 0; i < 4; i++) {
        unsigned __int128 d; uint64_t c = 0;
        for (int j = 0; j < 4; j++) { d = (unsigned __int128)a.v[j] * b.v[i] + t[j] + c; t[j] = (uint64_t)d; c = (uint64_t)(d >> 64); }
        d = (unsigned __int128)t[4] + c; t[4] = (uint64_t)d; t[5] = (uint64_t)(d >> 64);
        uint64_t m = t[0];                             /* -1/p modulo 2^64 is 1 */
        d = (unsigned __int128)m * lc_p.v[0] + t[0]; c = (uint64_t)(d >> 64);
        for (int j = 1; j < 4; j++) { d = (unsigned __int128)m * lc_p.v[j] + t[j] + c; t[j - 1] = (uint64_t)d; c = (uint64_t)(d >> 64); }
        d = (unsigned __int128)t[4] + c; t[3] = (uint64_t)d; t[4] = t[5] + (uint64_t)(d >> 64);
    }
    lc_fe r = { { t[0], t[1], t[2], t[3] } };
    if (t[4] || lc_ge(r.v, lc_p.v)) lc_subn(r.v, r.v, lc_p.v);
    return r;
}
static int lc_zero(lc_fe a) { return !(a.v[0] | a.v[1] | a.v[2] | a.v[3]); }
static lc_fe lc_raw(const uint8_t b[32]) { lc_fe r; for (int i = 0; i < 4; i++) { r.v[3 - i] = 0; for (int j = 0; j < 8; j++) r.v[3 - i] = r.v[3 - i] << 8 | b[8 * i + j]; } return r; }
static lc_fe lc_in(const uint8_t b[32])
{
    static const lc_fe rr = { { 3, 0xfffffffbffffffffull, 0xfffffffffffffffeull, 0x00000004fffffffdull } };
    return lc_mul(lc_raw(b), rr);
}
static void lc_out(lc_fe a, uint8_t b[32])
{
    static const lc_fe one = { { 1, 0, 0, 0 } };
    a = lc_mul(a, one);
    for (int i = 0; i < 32; i++) b[i] = (uint8_t)(a.v[3 - i / 8] >> (56 - 8 * (i % 8)));
}
static lc_fe lc_inv(lc_fe a)                           /* a^(p-2) */
{
    static const uint64_t e[4] = { 0xfffffffffffffffdull, 0x00000000ffffffffull, 0, 0xffffffff00000001ull };
    lc_fe r = a;                                       /* the highest bit of the exponent */
    for (int i = 254; i >= 0; i--) { r = lc_mul(r, r); if (e[i / 64] >> (i % 64) & 1) r = lc_mul(r, a); }
    return r;
}

typedef struct { lc_fe x, y, z; } lc_pt;               /* Jacobian; z 0: the point at infinity */
static lc_pt lc_dbl(lc_pt p)
{
    if (lc_zero(p.z)) return p;
    lc_fe d = lc_mul(p.z, p.z), g = lc_mul(p.y, p.y), b = lc_mul(p.x, g), t = lc_mul(lc_sub(p.x, d), lc_add(p.x, d));
    lc_fe al = lc_add(lc_add(t, t), t), b2 = lc_add(b, b), b4 = lc_add(b2, b2), g2 = lc_mul(g, g);
    lc_pt r;
    r.x = lc_sub(lc_sub(lc_mul(al, al), b4), b4);
    r.z = lc_mul(p.y, p.z); r.z = lc_add(r.z, r.z);
    g2 = lc_add(g2, g2); g2 = lc_add(g2, g2); g2 = lc_add(g2, g2);
    r.y = lc_sub(lc_mul(al, lc_sub(b4, r.x)), g2);
    return r;
}
static lc_pt lc_plus(lc_pt a, lc_pt b)
{
    if (lc_zero(a.z)) return b;
    if (lc_zero(b.z)) return a;
    lc_fe z1 = lc_mul(a.z, a.z), z2 = lc_mul(b.z, b.z), u1 = lc_mul(a.x, z2), u2 = lc_mul(b.x, z1);
    lc_fe s1 = lc_mul(a.y, lc_mul(b.z, z2)), s2 = lc_mul(b.y, lc_mul(a.z, z1)), h = lc_sub(u2, u1), w = lc_sub(s2, s1);
    if (lc_zero(h)) { if (lc_zero(w)) return lc_dbl(a); lc_pt o; memset(&o, 0, sizeof o); return o; }
    lc_fe h2 = lc_mul(h, h), h3 = lc_mul(h, h2), v = lc_mul(u1, h2);
    lc_pt r;
    r.x = lc_sub(lc_sub(lc_mul(w, w), h3), lc_add(v, v));
    r.y = lc_sub(lc_mul(w, lc_sub(v, r.x)), lc_mul(s1, h3));
    r.z = lc_mul(h, lc_mul(a.z, b.z));
    return r;
}
/* k times the point (x, y); 0 when that is no point of the curve or nothing comes out */
static int lc_times(const uint8_t k[32], const uint8_t x[32], const uint8_t y[32], uint8_t ox[32], uint8_t oy[32])
{
    static const uint8_t bb[32] = { 0x5a, 0xc6, 0x35, 0xd8, 0xaa, 0x3a, 0x93, 0xe7, 0xb3, 0xeb, 0xbd, 0x55, 0x76, 0x98, 0x86, 0xbc,
                                    0x65, 0x1d, 0x06, 0xb0, 0xcc, 0x53, 0xb0, 0xf6, 0x3b, 0xce, 0x3c, 0x3e, 0x27, 0xd2, 0x60, 0x4b };
    static const uint8_t o1[32] = { [31] = 1 };
    if (lc_ge(lc_raw(x).v, lc_p.v) || lc_ge(lc_raw(y).v, lc_p.v)) return 0;
    lc_pt q = { lc_in(x), lc_in(y), lc_in(o1) }, r;
    lc_fe x3 = lc_sub(lc_mul(lc_mul(q.x, q.x), q.x), lc_add(lc_add(q.x, q.x), q.x));
    if (!lc_zero(lc_sub(lc_mul(q.y, q.y), lc_add(x3, lc_in(bb))))) return 0;      /* a wrong point could give the key away */
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 256; i++) { r = lc_dbl(r); if (k[i / 8] >> (7 - i % 8) & 1) r = lc_plus(r, q); }
    if (lc_zero(r.z)) return 0;
    lc_fe zi = lc_inv(r.z), z2 = lc_mul(zi, zi);
    lc_out(lc_mul(r.x, z2), ox);
    lc_out(lc_mul(r.y, lc_mul(z2, zi)), oy);
    return 1;
}
/* the public key of k; 0: k is no good, take another */
static int lc_public(const uint8_t k[32], uint8_t x[32], uint8_t y[32])
{
    static const uint64_t order[4] = { 0xf3b9cac2fc632551ull, 0xbce6faada7179e84ull, 0xffffffffffffffffull, 0xffffffff00000000ull };
    static const uint8_t gx[32] = { 0x6b, 0x17, 0xd1, 0xf2, 0xe1, 0x2c, 0x42, 0x47, 0xf8, 0xbc, 0xe6, 0xe5, 0x63, 0xa4, 0x40, 0xf2,
                                    0x77, 0x03, 0x7d, 0x81, 0x2d, 0xeb, 0x33, 0xa0, 0xf4, 0xa1, 0x39, 0x45, 0xd8, 0x98, 0xc2, 0x96 };
    static const uint8_t gy[32] = { 0x4f, 0xe3, 0x42, 0xe2, 0xfe, 0x1a, 0x7f, 0x9b, 0x8e, 0xe7, 0xeb, 0x4a, 0x7c, 0x0f, 0x9e, 0x16,
                                    0x2b, 0xce, 0x33, 0x57, 0x6b, 0x31, 0x5e, 0xce, 0xcb, 0xb6, 0x40, 0x68, 0x37, 0xbf, 0x51, 0xf5 };
    lc_fe v = lc_raw(k);
    if (lc_zero(v) || lc_ge(v.v, order)) return 0;
    return lc_times(k, gx, gy, x, y);
}
#endif
