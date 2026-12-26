/*
 * fine.c -- the improved picture, see fine.h. GPL 3.
 *
 * Its memory has scale x scale points for each one of the video memory, as
 * 0xMMRRGGBB (MM: 0x80 if the mask bit is set). Textures are always read from the
 * real video memory. Drawing is put off until the end of a list of commands and
 * then done by two cores, each has every other strip of lines.
 */
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "fine.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define VW 1024
#define VH 512
#define QUEUE 32768                     /* words; AGPU_BUF_LEN of gpu_async.c */
#define likely_(x)   __builtin_expect(!!(x), 1)
#define unlikely_(x) __builtin_expect(!!(x), 0)

int fine_on, fine_shown, fine_copying, fine_lines;
static fine_config cfg;
static int       S;                     /* scale */
static uint16_t *vram;
static uint32_t *shadow;                /* VW * S wide */
static void     *shadow_mem;

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline uint32_t wide(unsigned p)
{
    unsigned r = p & 31, g = p >> 5 & 31, b = p >> 10 & 31;
    return (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) | (p >> 15) << 31;
}

/* ---------------- exact corners ----------------
   The GTE rounds to whole points, that makes everything tremble. What it was before
   is kept here and found again by the rounded position. */

#define WAYS 8
#define SETS 32768
typedef struct { uint32_t xy, when; float x, y, z; } corner_t;
typedef struct { corner_t c[WAYS]; } set_t;             /* the newest first; when 0: free */
static set_t   *corners;
static uint32_t clock_ = 1000, frames[8], now;          /* counts the corners; where the last frames began */

/* z 0: nothing known; u, v: what the texture has there more than its whole number;
   box (at the first corner): the part of the texture the surface has as a whole */
typedef struct { float x, y, z, u, v; uint32_t box; } exact_t;
static exact_t *exact;                                  /* for each word of the queue */

static inline unsigned set_of(int x, int y) { return (x & 0xFF) | (y & 0x7F) << 8; }

void
fine_vertex(int sx, int sy, float x, float y, float z)
{
    corner_t *c = corners[set_of(sx, sy)].c;
    uint32_t key = (uint32_t) (sy & 0xFFFF) << 16 | (sx & 0xFFFF);
    int      last = WAYS - 1;
    clock_++;
    if (c[0].xy == key && c[0].x == x && c[0].y == y && c[0].z == z) { c[0].when = clock_; return; }
    if (c[last].when >= frames[(now - 2) & 7]) {        /* full: one of those that came close together goes */
        uint32_t least = ~0u;
        for (int i = 1; i < WAYS; i++) if (c[i - 1].when - c[i].when < least) { least = c[i - 1].when - c[i].when; last = i; }
    }
    memmove(c + 1, c, last * sizeof *c);
    c->xy = key; c->when = clock_; c->x = x; c->y = y; c->z = z;
}

/* The same, by where it lies in the memory: this is certain, as long as the game
   does not copy it elsewhere. */
#define RAM (2 * 1024 * 1024)
#define SMALL 1024                                      /* the fast memory of the processor */
typedef struct { uint32_t xy; float x, y, z; } stored_t;
static stored_t *stored;                                /* one for each word */
const char *fine_ram;
int         fine_deep;
static int  trust;              /* rises with each polygon whose corners were all followed; one that was not costs a lot */

static inline stored_t *
place(uint32_t at)
{
    at &= 0x1FFFFFFF;
    if (at < 4 * RAM) return &stored[(at & (RAM - 1)) >> 2];
    if (at - 0x1F800000 < SMALL) return &stored[(RAM + at - 0x1F800000) >> 2];
    return NULL;
}

void
fine_corner(uint32_t at, int sx, int sy, float x, float y, float z)
{
    stored_t *t = place(at);
    if (!t) return;
    t->xy = (uint32_t) (sy & 0xFFFF) << 16 | (sx & 0xFFFF);
    t->x = x; t->y = y; t->z = z;
}

/* Copies: whether it was one shows in the end, the word itself has to be the same.
   It is looked for at its register, or, if it has moved on from there, by what it is. */
static const stored_t *from[32], *recent[256];
static inline unsigned recent_of(uint32_t v) { return (v ^ v >> 13 ^ v >> 5) & 255; }

void
fine_load(uint32_t at, uint32_t reg)
{
    if (!fine_on) return;
    const stored_t *f = place(at);
    from[reg] = f;
    if (f && f->z > 0) recent[recent_of(f->xy)] = f;
}

static inline const stored_t *
known(uint32_t reg, uint32_t v)
{
    const stored_t *f = from[reg];
    if (f && f->xy == v && f->z != 0) return f;
    f = recent[recent_of(v)];
    return f && f->xy == v && f->z > 0 ? f : NULL;
}

void
fine_save(uint32_t at, uint32_t v, uint32_t reg)
{
    if (!fine_on) return;
    const stored_t *f = known(reg, v);
    stored_t       *t;
    if (!(t = place(at))) return;
    if (f) *t = *f;
    else if (t->xy == v) t->z = 0;                      /* the same number, but nobody knows from where */
}

void
fine_take(uint32_t reg, int sx, int sy, float x, float y, float z)
{
    static stored_t taken[256];                         /* they stay for a while, another register may get it */
    static unsigned char next;
    stored_t *t = &taken[next++];
    t->xy = (uint32_t) (sy & 0xFFFF) << 16 | (sx & 0xFFFF);
    t->x = x; t->y = y; t->z = z;
    from[reg] = t;
    if (z > 0) recent[recent_of(t->xy)] = t;
}

/* back to the GTE, from the memory (reg < 0) or a register */
int
fine_known(uint32_t at, int reg, uint32_t *v, float *x, float *y, float *z)
{
    const stored_t *f = reg < 0 ? place(at) : known(reg, *v);
    if (!f || f->z == 0) return 0;
    *v = f->xy; *x = f->x; *y = f->y; *z = f->z;
    return 1;
}

void fine_frame(void) { frames[++now & 7] = clock_; }

/* The corners of one polygon: at[i] are the words with their positions. Several objects
   can have a corner at the same place; those that belong together were worked out
   one soon after the other. */
/* those that are known: worked out one soon after the other, at a similar depth? */
static int
together(const corner_t *best[4], int n)
{
    const corner_t *f = NULL;
    for (int i = 0; i < n; i++) {
        const corner_t *c = best[i];
        if (!c) continue;
        if (f && (c->when - f->when + 300 > 600 || c->z > 4 * f->z || f->z > 4 * c->z)) return 0;
        f = c;
    }
    return 1;
}

unsigned   fine_count[5];       /* polygons for the log: all corners followed, some, found by their place, nothing known; parts put together again */

/* A game that divides a near surface itself (into 4 or 16 parts, one after the other in the
   memory) takes whole numbers for the new corners and what the texture has there: by up to a
   point off, and with each step elsewhere. When such parts are found, the four or three outer
   corners say where the ones in between really are. */
static unsigned char  part_u[2][2][16][4], part_v[2][2][16][4];  /* [corners - 3][16 parts?][part][corner], 4 = the whole side */
static void
part_tables(void)
{
    static const unsigned char tri[4][3][2] = { { {0,0}, {1,0}, {0,1} }, { {1,0}, {2,0}, {1,1} }, { {0,1}, {1,1}, {0,2} }, { {1,1}, {0,1}, {1,0} } };
    for (int k = 0; k < 16; k++)
        for (int c = 0; c < 4; c++) {
            int a = k >> 2, b = k & 3;
            /* four corners: like a Z, in the large and in the small */
            part_u[1][1][k][c] = (a & 1) * 2 + (b & 1) + (c & 1); part_v[1][1][k][c] = (a >> 1) * 2 + (b >> 1) + (c >> 1);
            if (k < 4) { part_u[1][0][k][c] = ((k & 1) + (c & 1)) * 2; part_v[1][0][k][c] = ((k >> 1) + (c >> 1)) * 2; }
            if (c == 3) continue;
            if (k < 4) { part_u[0][0][k][c] = tri[k][c][0] * 2; part_v[0][0][k][c] = tri[k][c][1] * 2; }
            /* the corner c of the small one within the large one */
            int s = tri[b][c][0], t = tri[b][c][1], o = 2 - s - t;
            part_u[0][1][k][c] = (o * tri[a][0][0] + s * tri[a][1][0] + t * tri[a][2][0]);
            part_v[0][1][k][c] = (o * tri[a][0][1] + s * tri[a][1][1] + t * tri[a][2][1]);
        }
}

typedef struct { double x, y, w, u, v; } outer_t;
static struct { uint32_t first, step, when, size, xy[4]; outer_t c[4]; } whole[256];

static outer_t
outer_of(const uint32_t *p, uint32_t word)              /* p: its word with the position */
{
    const stored_t *t = &stored[word];
    double w = t->z > 0 ? t->z : t->z + FINE_SPACE;
    return (outer_t) { t->z > 0 ? t->x * w : t->x, t->z > 0 ? t->y * w : t->y, w, p[1] & 255, p[1] >> 8 & 255 };
}

static outer_t
between(const outer_t *c, int n, int s, int t)
{
    double a = s / 4., b = t / 4., k[4] = { (1 - a) * (1 - b), a * (1 - b), (1 - a) * b, a * b };
    if (n == 3) { k[0] = 1 - a - b; k[1] = a; k[2] = b; }
    outer_t o = { 0, 0, 0, 0, 0 };
    for (int i = 0; i < n; i++) { o.x += k[i] * c[i].x; o.y += k[i] * c[i].y; o.w += k[i] * c[i].w; o.u += k[i] * c[i].u; o.v += k[i] * c[i].v; }
    return o;
}

static void
whole_again(const uint32_t *list, uint32_t word, const unsigned char *at, int n, unsigned pos)
{
    const uint32_t cmd = list[0] >> 24, step = at[1] - at[0], len = 2 + (step == 2 ? n * 2 : n * 3 - 1);        /* with the tag in front */
    for (int big = 1; big >= 0; big--) {
        const int size = big ? 16 : 4;
        const unsigned char (*pu)[4] = part_u[n - 3][big], (*pv)[4] = part_v[n - 3][big];
        for (int i = 0; i < size; i++) {
            if (word < i * len || word + (size - i) * len >= RAM / 4) continue;
            const uint32_t *b = list - i * len, first = word - i * len;
            /* a look at the first ones is enough for nearly all */
            if (b[at[1]] != b[len + at[0]] || b[at[2]] != b[2 * len + at[0]] || b[0] >> 24 != cmd || b[len] >> 24 != cmd) continue;
            if (big && b[len + at[1]] != b[4 * len + at[0]]) continue;
            /* where the outer corners are */
            int op[4] = { 0, big ? 5 : 1, big ? 10 : 2, n == 4 ? size - 1 : 0 };
            __typeof__(&whole[0]) h = &whole[(first ^ first >> 8) & 255];
            int same = h->first == first && h->step == len && h->when == now && h->size == (uint32_t) size;
            for (int c = 0; c < n && same; c++) same = h->xy[c] == b[op[c] * len + at[c]];
            if (!same) {
                outer_t o[4];
                int ok = 1;
                for (int c = 0; c < n; c++) o[c] = outer_of(b + op[c] * len + at[c], first + op[c] * len + at[c]);
                for (int k = 0; k < size && ok; k++) {
                    ok = b[k * len] >> 24 == cmd;
                    for (int c = 0; c < n && ok; c++) {
                        const uint32_t *p = b + k * len + at[c];
                        const stored_t *t = &stored[first + k * len + at[c]];
                        if (t->z == 0 || t->xy != p[0]) { ok = 0; break; }
                        outer_t is = outer_of(p, first + k * len + at[c]), to = between(o, n, pu[k][c], pv[k][c]);
                        ok = fabs(is.w - to.w) < 4 && fabs(is.x - to.x) < 4096 && fabs(is.y - to.y) < 4096
                             && to.u - is.u > -0.01 && to.u - is.u < 1.01 && to.v - is.v > -0.01 && to.v - is.v < 1.01;
                    }
                }
                if (!ok) continue;
                h->first = first; h->step = len; h->when = now; h->size = size;
                for (int c = 0; c < n; c++) { h->xy[c] = b[op[c] * len + at[c]]; h->c[c] = o[c]; }
            }
            for (int c = 0; c < n; c++) {
                outer_t  to = between(h->c, n, pu[i][c], pv[i][c]);
                exact_t *e = &exact[(pos + at[c]) & (QUEUE - 1)];
                e->u = to.u - (list[at[c] + 1] & 255); e->v = to.v - (list[at[c] + 1] >> 8 & 255);
                if (e->z > 0 && to.w >= 1) { e->x = to.x / to.w; e->y = to.y / to.w; e->z = to.w; }
                else { e->x = to.x; e->y = to.y; e->z = to.w - FINE_SPACE; }
            }
            int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
            for (int c = 0; c < n; c++) {
                int u = (int) h->c[c].u, v = (int) h->c[c].v;
                if (u < u0) u0 = u;
                if (u > u1) u1 = u;
                if (v < v0) v0 = v;
                if (v > v1) v1 = v;
            }
            exact[(pos + at[0]) & (QUEUE - 1)].box = u0 | u1 << 8 | v0 << 16 | (uint32_t) v1 << 24;
            fine_count[4]++;
            return;
        }
    }
}

static int followed;            /* does it work with this game that they are followed through the memory? */
struct fine_odd fine_odd;
static void
odd(const uint32_t *list, const unsigned char *at, int n, unsigned pos)
{
    fine_odd.cmd = list[0] >> 24;
    fine_odd.n = n;
    for (int i = 0; i < n; i++) { fine_odd.xy[i] = list[at[i]]; fine_odd.z[i] = exact[(pos + at[i]) & (QUEUE - 1)].z; }
}
static void
note_polygon(unsigned pos, const uint32_t *list, const unsigned char *at, int n)
{
    const corner_t *c[4][WAYS], *best[4] = { NULL, NULL, NULL, NULL };
    int      k[4], hits = 0, many = 0;
    uint32_t oldest = frames[(now - 6) & 7];
    size_t   ram = (const char *) list - fine_ram;
    for (int i = 0; i < n; i++) exact[(pos + at[i]) & (QUEUE - 1)].u = exact[(pos + at[i]) & (QUEUE - 1)].v = 0;
    exact[(pos + at[0]) & (QUEUE - 1)].box = 0;
    if (ram < RAM - 64) {
        const stored_t *t[4];
        for (int i = 0; i < n; i++) {
            t[i] = &stored[(ram >> 2) + at[i]];
            hits += t[i]->z != 0 && t[i]->xy == list[at[i]];
        }
        if (hits == n) {
            fine_count[0]++;
            if (followed < 2000) followed += 4;
            if (trust < 4000 && ++trust > 1000) fine_deep = cfg.steady == 2;
            for (int i = 0; i < n; i++) { exact_t *e = &exact[(pos + at[i]) & (QUEUE - 1)]; e->x = t[i]->x; e->y = t[i]->y; e->z = t[i]->z; }
            if (fine_deep && list[0] >> 26 & 1) whole_again(list, ram >> 2, at, n, pos);
            return;
        }
        if (hits) {                                     /* the rest by its place, at about the same depth */
            fine_count[1]++;
            if ((trust -= 100) < 0) trust = 0;
            fine_deep = cfg.steady == 2 && trust > 1000;
            float z = 0;
            for (int i = 0; i < n; i++) if (t[i]->z > 0 && t[i]->xy == list[at[i]]) z = t[i]->z;
            for (int i = 0; i < n; i++) {
                exact_t *e = &exact[(pos + at[i]) & (QUEUE - 1)];
                if (t[i]->z != 0 && t[i]->xy == list[at[i]]) { e->x = t[i]->x; e->y = t[i]->y; e->z = t[i]->z; continue; }
                e->z = 0;
                uint32_t p = list[at[i]];
                int      x = (int32_t) (p << 21) >> 21, y = (int32_t) (p << 5) >> 21;
                uint32_t key = (uint32_t) (y & 0xFFFF) << 16 | (x & 0xFFFF);
                const corner_t *q = corners[set_of(x, y)].c;
                for (int j = 0; j < WAYS && q[j].when > oldest; j++)
                    if (q[j].xy == key && (e->z == 0 || fabsf(q[j].z - z) < fabsf(e->z - z))) { e->x = q[j].x; e->y = q[j].y; e->z = q[j].z; }
            }
            for (int i = 0; i < n; i++) if (exact[(pos + at[i]) & (QUEUE - 1)].z == 0) { odd(list, at, n, pos); break; }
            return;
        }
    }
    for (int i = 0; i < n; i++) {
        uint32_t p = list[at[i]];
        int      x = (int32_t) (p << 21) >> 21, y = (int32_t) (p << 5) >> 21;
        uint32_t key = (uint32_t) (y & 0xFFFF) << 16 | (x & 0xFFFF);
        const corner_t *q = corners[set_of(x, y)].c;
        k[i] = 0;
        for (int j = 0; j < WAYS && q[j].when > oldest; j++) if (q[j].xy == key) c[i][k[i]++] = &q[j];
        if (k[i]) { hits++; best[i] = c[i][0]; }
        if (k[i] > 1) many = 1;
    }
    /* Pictures without depth lie at such a place by chance: moved a little, there would be
       gaps between them. So all of them have to be known, or, where nothing can be followed
       (and a polygon that was cut has new corners), those that are have to fit together. */
    fine_count[hits == n ? 2 : 3]++;
    if (followed > 0) followed--;
    if (hits < n && (followed > 200 || hits < 2 || !together(best, n))) memset(best, 0, sizeof best);
    else if (many) {
        uint32_t least = ~0u;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < k[i]; j++) {            /* with this one: who is the nearest of each of the others? */
                const corner_t *with[4] = { NULL, NULL, NULL, NULL };
                uint32_t far = 0;
                for (int a = 0; a < n; a++) {
                    uint32_t near = ~0u;
                    for (int b = 0; b < k[a]; b++) {
                        uint32_t d = c[a][b]->when > c[i][j]->when ? c[a][b]->when - c[i][j]->when : c[i][j]->when - c[a][b]->when;
                        if (d < near) { near = d; with[a] = c[a][b]; }
                    }
                    if (k[a]) far += near;
                }
                if (far < least) { least = far; memcpy(best, with, sizeof best); }
            }
    }
    for (int i = 0; i < n; i++) {
        exact_t *e = &exact[(pos + at[i]) & (QUEUE - 1)];
        if (best[i]) { e->x = best[i]->x; e->y = best[i]->y; e->z = best[i]->z; }
        else e->z = 0;
    }
}

static const unsigned char length[256] = {
    [0x02] = 2,
    [0x20 ... 0x23] = 3, [0x24 ... 0x27] = 6, [0x28 ... 0x2b] = 4, [0x2c ... 0x2f] = 8,
    [0x30 ... 0x33] = 5, [0x34 ... 0x37] = 8, [0x38 ... 0x3b] = 7, [0x3c ... 0x3f] = 11,
    [0x40 ... 0x47] = 2, [0x48 ... 0x4f] = 3, [0x50 ... 0x57] = 3, [0x58 ... 0x5f] = 4,
    [0x60 ... 0x63] = 2, [0x64 ... 0x67] = 3, [0x68 ... 0x6b] = 1, [0x6c ... 0x6f] = 2,
    [0x70 ... 0x73] = 1, [0x74 ... 0x77] = 2, [0x78 ... 0x7b] = 1, [0x7c ... 0x7f] = 2,
    [0x80 ... 0x9f] = 3, [0xa0 ... 0xdf] = 2
};

static int
words_of(const uint32_t *list, int left)
{
    int cmd = list[0] >> 24, len = 1 + length[cmd];
    if ((cmd & 0xE8) == 0x48) {                 /* a chain of lines, until the end mark */
        int step = cmd & 0x10 ? 2 : 1;
        for (len = cmd & 0x10 ? 4 : 3; len < left; len += step)
            if ((list[len] & 0xF000F000) == 0x50005000) return len + 1;
        return left;
    }
    return len;
}

/* where the words with the positions are, how many */
static int
corner_words(int cmd, unsigned char *at)
{
    int n = cmd & 8 ? 4 : 3, step = 1 + (cmd >> 2 & 1) + (cmd >> 4 & 1);
    for (int i = 0; i < n; i++) at[i] = 1 + i * step;
    return n;
}

void
fine_note(unsigned pos, const uint32_t *list, int words)
{
    if (!fine_on) return;
    for (int i = 0; i < words; ) {
        int cmd = list[i] >> 24, len = words_of(list + i, words - i);
        if (i + len > words) break;
        if (cmd >= 0xD0 && cmd < 0xE0) break;           /* one of gpu_async.c's own */
        if ((cmd & 0xE0) == 0x20) {
            unsigned char at[4];
            int n = corner_words(cmd, at);
            note_polygon(pos + i, list + i, at, n);
        }
        i += len;
    }
}

/* ---------------- textures ----------------
   Pages of 256 x 256 points in full colours, unpacked piece by piece when needed.
   A colour has 0xFE or 0xFF (half transparent) above it, 0 is not to be drawn. */

#define PAGES 192
typedef struct {
    uint32_t  key;                      /* 0: free */
    uint32_t  state;                    /* changes[] when it was unpacked */
    uint32_t  seen;                     /* anything[] at the last look */
    uint32_t  batch, used;
    uint64_t  have[4];                  /* 16 x 16 pieces of 16 x 16 points */
    uint64_t  holes[4];                 /* those with points that are not drawn */
    uint32_t *pixels;
} page_t;
static page_t   pages[PAGES];
static short    hash[1024];
static uint32_t *page_mem;
static uint32_t changes[16][16];        /* for each 64 x 32 of the video memory */
static uint32_t anything = 1, batch = 1, uses;

static void
changed(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    int y0 = y >> 5, y1 = (y + h - 1) >> 5, x0 = x >> 6, x1 = (x + w - 1) >> 6;
    if (y1 - y0 > 15) y1 = y0 + 15;
    if (x1 - x0 > 15) x1 = x0 + 15;
    for (int j = y0; j <= y1; j++) for (int i = x0; i <= x1; i++) changes[j & 15][i & 15]++;
    anything++;
}

static void run_batch(void);

static struct { int x0, y0, x1, y1, dirty; } area;      /* what may be drawn, 0..; dirty: something was, since changed () */

static void
area_changed(void)
{
    if (area.dirty) changed(area.x0, area.y0, area.x1 - area.x0, area.y1 - area.y0);
    area.dirty = 0;
}

static uint32_t
state_of(uint32_t key)
{
    int      tx = key & 15, ty = key >> 4 & 1, depth = key >> 5 & 3;
    uint32_t s = 0;
    int      wide64 = depth == 0 ? 1 : depth == 1 ? 2 : 4;
    for (int j = 0; j < 8; j++) for (int i = 0; i < wide64; i++) s = s * 31 + changes[ty * 8 + j][(tx + i) & 15];
    if (depth < 2) {
        int cx = key >> 8 & 63, cy = key >> 14 & 511;
        for (int i = cx >> 2; i <= (cx + (depth ? 15 : 0)) >> 2; i++) s = s * 31 + changes[cy >> 5][i & 15];
    }
    return s;
}

/* does the page (or its colours) lie where was drawn? */
static int
in_area(uint32_t key)
{
    int tx = (key & 15) * 64, ty = (key >> 4 & 1) * 256, depth = key >> 5 & 3, w = depth == 0 ? 64 : depth == 1 ? 128 : 256;
    if (tx < area.x1 && tx + w > area.x0 && ty < area.y1 && ty + 256 > area.y0) return 1;
    if (depth < 2) {
        int cx = (key >> 8 & 63) * 16, cy = key >> 14 & 511;
        if (cy >= area.y0 && cy < area.y1 && cx < area.x1 && cx + (depth ? 256 : 16) > area.x0) return 1;
    }
    return 0;
}

static page_t *
page_of(uint32_t texpage, uint32_t clut)
{
    int depth = texpage >> 7 & 3;
    if (depth == 3) depth = 2;
    uint32_t key = 0x80000000u | (texpage & 31) | depth << 5 | (depth < 2 ? (clut & 0x7FFF) << 8 : 0);
    static page_t *last;
    if (area.dirty && in_area(key)) area_changed();
    if (last && last->key == key && last->seen == anything) { last->batch = batch; return last; }

    unsigned h = (key ^ key >> 9 ^ key >> 17) & 1023;
    page_t *p = NULL;
    for (int k = 0; k < 8 && !p; k++) { int i = hash[(h + k) & 1023]; if (i >= 0 && pages[i].key == key) p = &pages[i]; }
    if (!p) {                                           /* the one that has not been used for the longest time */
        p = &pages[0];
        for (int i = 1; i < PAGES; i++) if (pages[i].used < p->used) p = &pages[i];
        if (p->batch == batch && p->key) run_batch();
        for (int k = 0; k < 1024; k++) if (hash[k] == p - pages) hash[k] = -1;
        int at = h;
        for (int k = 0; k < 8; k++) if (hash[(h + k) & 1023] < 0) { at = (h + k) & 1023; break; }
        if (hash[at] >= 0) pages[hash[at]].used = 0;    /* its page will not be found again */
        hash[at] = (short) (p - pages);
        p->key = key;
        p->seen = 0;
        p->state = ~0u;
        memset(p->have, 0, sizeof p->have);
    }
    if (p->seen != anything) {
        uint32_t s = state_of(key);
        if (s != p->state) {
            if (p->batch == batch) run_batch();         /* someone still waits for the old one */
            memset(p->have, 0, sizeof p->have);
            p->state = s;
        }
        p->seen = anything;
    }
    p->batch = batch;
    p->used = ++uses;
    return last = p;
}

static inline uint32_t texel(unsigned c) { return c ? (wide(c) & 0xFFFFFF) | (c & 0x8000 ? 0xFF000000u : 0xFE000000u) : 0; }

static void
unpack(page_t *p, int bx, int by)
{
    int tx = (p->key & 15) * 64, ty = (p->key >> 4 & 1) * 256, depth = p->key >> 5 & 3;
    uint32_t *d = p->pixels + by * 16 * 256 + bx * 16;
    const uint16_t *clut = vram + (p->key >> 14 & 511) * VW;
    int cx = (p->key >> 8 & 63) * 16;
    if (depth == 0) {
        uint32_t c[16];
        for (int i = 0; i < 16; i++) c[i] = texel(clut[(cx + i) & 1023]);
        for (int y = 0; y < 16; y++, d += 256) {
            const uint16_t *s = vram + (ty + by * 16 + y) * VW;
            for (int i = 0; i < 4; i++) {
                unsigned v = s[(tx + bx * 4 + i) & 1023];
                d[i * 4] = c[v & 15]; d[i * 4 + 1] = c[v >> 4 & 15]; d[i * 4 + 2] = c[v >> 8 & 15]; d[i * 4 + 3] = c[v >> 12];
            }
        }
    } else if (depth == 1) {
        for (int y = 0; y < 16; y++, d += 256) {
            const uint16_t *s = vram + (ty + by * 16 + y) * VW;
            for (int i = 0; i < 8; i++) {
                unsigned v = s[(tx + bx * 8 + i) & 1023];
                d[i * 2] = texel(clut[(cx + (v & 255)) & 1023]);
                d[i * 2 + 1] = texel(clut[(cx + (v >> 8)) & 1023]);
            }
        }
    } else
        for (int y = 0; y < 16; y++, d += 256) {
            const uint16_t *s = vram + (ty + by * 16 + y) * VW;
            for (int i = 0; i < 16; i++) d[i] = texel(s[(tx + bx * 16 + i) & 1023]);
        }
}

static void
need(page_t *p, int u0, int v0, int u1, int v1)
{
    for (int y = v0 >> 4; y <= v1 >> 4; y++)
        for (int x = u0 >> 4; x <= u1 >> 4; x++) {
            uint64_t *h = &p->have[y >> 2], m = 1ull << ((y & 3) * 16 + x);
            if (!(*h & m)) {
                unpack(p, x, y);
                *h |= m;
                const uint32_t *d = p->pixels + y * 16 * 256 + x * 16;
                uint32_t all = ~0u;
                for (int j = 0; j < 16; j++, d += 256) for (int i = 0; i < 16; i++) all &= d[i];
                if (all >> 31) p->holes[y >> 2] &= ~m; else p->holes[y >> 2] |= m;
            }
        }
}

/* ---------------- what has to be drawn ---------------- */

enum { TEXTURE = 1, RAW = 2, SHADED = 4, SMOOTH = 8, DEPTH = 16, HALF = 32, DITHER = 64, QUANT = 128, WINDOW = 256, BOX = 512, GROW = 1024, SOLID = 2048 };
typedef struct {
    int   flags, blend, y0, y1, cx0, cx1;               /* lines y0 .. y1 - 1, columns cx0 .. cx1 - 1 at most */
    uint32_t set, check;                                /* mask bit */
    float ya, yb, yc, xa, xb, ac, ab, bc;               /* edges: a the highest, c the lowest corner; slopes */
    float ox, oy;                                       /* where the values below are valid */
    float r, rx, ry, g, gx, gy, b, bx, by;
    float u, ux, uy, v, vx, vy, q, qx, qy;
    const uint32_t *tex;
    int   umin, umax, vmin, vmax;
    unsigned char uand, uor, vand, vor;
    uint32_t color;
} prim_t;

#define PRIMS 1024
static prim_t *prims;
static int     nprims;
static float   work;                    /* points in them, about */

static uint32_t ex[8];
static int ofs_x, ofs_y;

#define CHUNK 64
static const signed char pattern[4][4] = { { -4, 0, -3, 1 }, { 2, -2, 3, -1 }, { -3, 1, -4, 0 }, { 3, -1, 2, -2 } };
static uint16_t unmul[256];

static inline unsigned wu(const prim_t *p, int u) { return p->flags & WINDOW ? ((unsigned) u & p->uand) | p->uor : (unsigned) u & 255; }
static inline unsigned wv(const prim_t *p, int v) { return p->flags & WINDOW ? ((unsigned) v & p->vand) | p->vor : (unsigned) v & 255; }

/* u, v half a point less already: mixed from the four around it */
static uint32_t
fetch_slow(const prim_t *p, uint32_t *restrict out, int n, int u, int v, int du, int dv)
{
    const uint32_t *tex = p->tex;
    const int umin = p->umin, umax = p->umax, vmin = p->vmin, vmax = p->vmax;
    uint32_t any = 0;
    for (int i = 0; i < n; i++, u += du, v += dv) {
        int a = u >> 16, b = v >> 16;
        unsigned fu = u >> 12 & 15, fv = v >> 12 & 15;
        int a1 = imin(imax(a + 1, umin), umax), b1 = imin(imax(b + 1, vmin), vmax);
        a = imin(imax(a, umin), umax);
        b = imin(imax(b, vmin), vmax);
        const uint32_t *t0, *t1;
        if (unlikely_(p->flags & WINDOW)) { a = wu(p, a); a1 = wu(p, a1); t0 = tex + (wv(p, b) << 8); t1 = tex + (wv(p, b1) << 8); }
        else { t0 = tex + (b << 8); t1 = tex + (b1 << 8); }
        uint32_t c00 = t0[a], c01 = t0[a1], c10 = t1[a], c11 = t1[a1], c;
        uint32_t near = fv < 8 ? (fu < 8 ? c00 : c01) : (fu < 8 ? c10 : c11);
#ifdef __ARM_NEON
        uint8x8_t  l = vcreate_u8((uint64_t) c10 << 32 | c00), r = vcreate_u8((uint64_t) c11 << 32 | c01);
        uint16x8_t h = vmlal_u8(vmull_u8(l, vdup_n_u8(16 - fu)), r, vdup_n_u8(fu));
        uint16x4_t s = vmla_n_u16(vmul_n_u16(vget_low_u16(h), 16 - fv), vget_high_u16(h), fv);
        c = vget_lane_u32(vreinterpret_u32_u8(vshrn_n_u16(vcombine_u16(s, s), 8)), 0);
#else
        c = 0;
        for (int k = 0; k < 32; k += 8)
            c |= (((c00 >> k & 255) * (16 - fu) + (c01 >> k & 255) * fu) * (16 - fv)
                + ((c10 >> k & 255) * (16 - fu) + (c11 >> k & 255) * fu) * fv) >> 8 << k;
#endif
        unsigned al = c >> 24;
        if (unlikely_(al < 250)) {                      /* at the edge of what is not drawn */
            if (al < 128) { out[i] = 0; continue; }
            unsigned m = unmul[al], cr = (c >> 16 & 255) * m >> 8, cg = (c >> 8 & 255) * m >> 8, cb = (c & 255) * m >> 8;
            c = (cr > 255 ? 255 : cr) << 16 | (cg > 255 ? 255 : cg) << 8 | (cb > 255 ? 255 : cb);
        }
        if (!near) near = c00 ? c00 : c01 ? c01 : c10 ? c10 : c11;
        any |= out[i] = (c & 0xFFFFFF) | (near & 0xFF000000u);
    }
    return any;
}

/* n points of the texture from u, v (16.16) on; 0: nothing there. Returns if there is anything. */
static uint32_t
fetch(const prim_t *p, uint32_t *restrict out, int n, int u, int v, int du, int dv)
{
    const uint32_t *tex = p->tex;
    const int umin = p->umin, umax = p->umax, vmin = p->vmin, vmax = p->vmax;
    uint32_t any = 0;
    if (!(p->flags & SMOOTH)) {
        for (int i = 0; i < n; i++, u += du, v += dv) {
            int a = imin(imax(u >> 16, umin), umax), b = imin(imax(v >> 16, vmin), vmax);
            any |= out[i] = tex[wv(p, b) << 8 | wu(p, a)];
        }
        return any;
    }
    u -= 32768;
    v -= 32768;
    int i = 0;
#ifdef __ARM_NEON
    if (!(p->flags & WINDOW)) {                         /* four at once */
        static const int32_t count[4] = { 0, 1, 2, 3 };
        const int32x4_t c0 = vld1q_s32(count), u0 = vdupq_n_s32(umin), u1 = vdupq_n_s32(umax), v0 = vdupq_n_s32(vmin), v1 = vdupq_n_s32(vmax), one = vdupq_n_s32(1);
        const uint32x4_t fifteen = vdupq_n_u32(15);
        const uint8x16_t sixteen = vdupq_n_u8(16);
        int32x4_t U = vmlaq_n_s32(vdupq_n_s32(u), c0, du), V = vmlaq_n_s32(vdupq_n_s32(v), c0, dv);
        const int32x4_t dU = vdupq_n_s32(du * 4), dV = vdupq_n_s32(dv * 4);
        uint32x4_t seen = vdupq_n_u32(0), t[4] = { seen, seen, seen, seen };
        int      ca = 1 << 20, cb = 0, uu = u, vv = v;  /* between which points of the texture; their colours are in t */
        uint32_t solid = 0;
        for (; i + 4 <= n; i += 4, U = vaddq_s32(U, dU), V = vaddq_s32(V, dV), uu += du * 4, vv += dv * 4) {
            /* the texture is much enlarged: all four lie between the same points */
            if ((((uu ^ (uu + du * 3)) | (vv ^ (vv + dv * 3))) >> 16) == 0) {
                if (ca != uu >> 16 || cb != vv >> 16) {
                    ca = uu >> 16; cb = vv >> 16;
                    int a = imin(imax(ca, umin), umax), a1 = imin(imax(ca + 1, umin), umax);
                    const uint32_t *l0 = tex + (imin(imax(cb, vmin), vmax) << 8), *l1 = tex + (imin(imax(cb + 1, vmin), vmax) << 8);
                    solid = (l0[a] & l0[a1] & l1[a] & l1[a1]) >> 31;
                    t[0] = vld1q_dup_u32(l0 + a); t[1] = vld1q_dup_u32(l0 + a1); t[2] = vld1q_dup_u32(l1 + a); t[3] = vld1q_dup_u32(l1 + a1);
                }
                goto mix;
            }
            ca = 1 << 20;
            {
            int32x4_t a = vshrq_n_s32(U, 16), b = vshrq_n_s32(V, 16), a1 = vaddq_s32(a, one), b1 = vaddq_s32(b, one);
            a = vminq_s32(vmaxq_s32(a, u0), u1); a1 = vminq_s32(vmaxq_s32(a1, u0), u1);
            b = vshlq_n_s32(vminq_s32(vmaxq_s32(b, v0), v1), 8); b1 = vshlq_n_s32(vminq_s32(vmaxq_s32(b1, v0), v1), 8);
            int32x4_t at[4] = { vorrq_s32(b, a), vorrq_s32(b, a1), vorrq_s32(b1, a), vorrq_s32(b1, a1) };
#define FOUR(k) { uint64_t l = vgetq_lane_u64(vreinterpretq_u64_s32(at[k]), 0), h = vgetq_lane_u64(vreinterpretq_u64_s32(at[k]), 1); \
                  t[k] = vld1q_dup_u32(tex + (uint32_t) l); t[k] = vld1q_lane_u32(tex + (l >> 32), t[k], 1); \
                  t[k] = vld1q_lane_u32(tex + (uint32_t) h, t[k], 2); t[k] = vld1q_lane_u32(tex + (h >> 32), t[k], 3); }
            FOUR(0) FOUR(1) FOUR(2) FOUR(3)
            solid = vminvq_u32(vandq_u32(vandq_u32(t[0], t[1]), vandq_u32(t[2], t[3]))) >> 31;
            }
        mix:
            if (unlikely_(!solid)) {                    /* something is not to be drawn: see above */
                any |= fetch_slow(p, out + i, 4, uu, vv, du, dv);
                continue;
            }
            {
            uint32x4_t fu = vandq_u32(vshrq_n_u32(vreinterpretq_u32_s32(U), 12), fifteen), fv = vandq_u32(vshrq_n_u32(vreinterpretq_u32_s32(V), 12), fifteen);
            uint8x16_t fu8 = vreinterpretq_u8_u32(vmulq_n_u32(fu, 0x01010101)), fv8 = vreinterpretq_u8_u32(vmulq_n_u32(fv, 0x01010101)), gu8 = vsubq_u8(sixteen, fu8), gv8 = vsubq_u8(sixteen, fv8);
            uint8x16_t t0 = vreinterpretq_u8_u32(t[0]), t1 = vreinterpretq_u8_u32(t[1]), t2 = vreinterpretq_u8_u32(t[2]), t3 = vreinterpretq_u8_u32(t[3]);
            uint16x8_t top_l = vmlal_u8(vmull_u8(vget_low_u8(t0), vget_low_u8(gu8)), vget_low_u8(t1), vget_low_u8(fu8)), top_h = vmlal_u8(vmull_u8(vget_high_u8(t0), vget_high_u8(gu8)), vget_high_u8(t1), vget_high_u8(fu8));
            uint16x8_t bot_l = vmlal_u8(vmull_u8(vget_low_u8(t2), vget_low_u8(gu8)), vget_low_u8(t3), vget_low_u8(fu8)), bot_h = vmlal_u8(vmull_u8(vget_high_u8(t2), vget_high_u8(gu8)), vget_high_u8(t3), vget_high_u8(fu8));
            uint16x8_t l = vmlaq_u16(vmulq_u16(top_l, vmovl_u8(vget_low_u8(gv8))), bot_l, vmovl_u8(vget_low_u8(fv8))), h = vmlaq_u16(vmulq_u16(top_h, vmovl_u8(vget_high_u8(gv8))), bot_h, vmovl_u8(vget_high_u8(fv8)));
            uint32x4_t r = vreinterpretq_u32_u8(vcombine_u8(vshrn_n_u16(l, 8), vshrn_n_u16(h, 8)));
            uint32x4_t right = vcgeq_u32(fu, vdupq_n_u32(8)), below = vcgeq_u32(fv, vdupq_n_u32(8));
            uint32x4_t near = vbslq_u32(below, vbslq_u32(right, t[3], t[2]), vbslq_u32(right, t[1], t[0]));
            r = vbslq_u32(vdupq_n_u32(0xFFFFFF), r, near);
            seen = vorrq_u32(seen, r);
            vst1q_u32(out + i, r);
            }
        }
        any |= vmaxvq_u32(seen);
        u += du * i;
        v += dv * i;
    }
#endif
    return any | fetch_slow(p, out + i, n - i, u, v, du, dv);
}

static void
span(const prim_t *p, int y, int x0, int x1, int left, int right)   /* x0 .. x1 of left .. right */
{
    uint32_t *d = shadow + (size_t) y * VW * S + x0;
    float fy = y - p->oy;
    const int fl = p->flags;
    const float u0 = p->u + p->uy * fy, v0 = p->v + p->vy * fy, q0 = p->q + p->qy * fy;
    int   known = -1;                                   /* the last place that was worked out */
    float ka = 0, kb = 0, kq = 0;
    for (int x = x0; x < x1; ) {
        int n = imin(x1 - x, CHUNK);
        uint32_t c[CHUNK + 8] __attribute__((aligned(16)));
        float fx = x - p->ox;

        if (fl & TEXTURE) {
            uint32_t any = 0;
            if (fl & DEPTH) {
                /* Right every 16 points, straight between them; closer where it bends. The places
                   are the same whatever part of the line is drawn: what stands in front of a
                   surface must not move its texture. */
                const float ox = p->ox, ux = p->ux, vx = p->vx, qx = p->qx;
                for (int i = 0; i < n; ) {
                    const int g = (x + i) & ~15;
                    int from = imax(g, left), to = imin(g + 16, right);
#define AT(X, U, V, Q) { float w = (X) - ox; Q = fmaxf(q0 + qx * w, 1e-4f); float r = 65536.f / Q; U = (u0 + ux * w) * r; V = (v0 + vx * w) * r; }
                    float a, b, q, a1, b1, q1;
                    if (from == known) { a = ka; b = kb; q = kq; } else AT(from, a, b, q)
                    AT(to, a1, b1, q1)
                    known = to; ka = a1; kb = b1; kq = q1;
                    /* how far beside it the middle would be, in 1/65536 */
                    float bend = fmaxf(fabsf(a1 - a), fabsf(b1 - b)) * fabsf(qx) * (to - from) / fminf(q, q1);
                    int step = bend > 262144.f ? 4 : bend > 65536.f ? 8 : 16;         /* a quarter of a point of the texture */
                    const int end = imin(to, x + n);
                    while (x + i < end) {
                        if (step < 16) {
                            const int s = (x + i) & ~(step - 1), f = imax(s, left), t = imin(s + step, right);
                            if (f != from) { if (f == to) { a = a1; b = b1; } else AT(f, a, b, q) }
                            AT(t, a1, b1, q1)
                            from = f; to = t;
                        }
                        const float k = 1.f / (to - from);
                        const int m = imin(to, x + n) - (x + i), du = (int) ((a1 - a) * k), dv = (int) ((b1 - b) * k), off = x + i - from;
                        any |= fetch(p, c + i, m, (int) a + du * off, (int) b + dv * off, du, dv);
                        i += m;
                    }
#undef AT
                }
            } else any = fetch(p, c, n, (int) floorf((u0 + p->ux * fx) * 65536.f + 32.f), (int) floorf((v0 + p->vx * fx) * 65536.f + 32.f), (int) lrintf(p->ux * 65536.f), (int) lrintf(p->vx * 65536.f));
            if (!any) { x += n; d += n; continue; }
        }

        if (!(fl & RAW) || !(fl & TEXTURE)) {
            if (fl & SHADED) {
                float r = p->r + p->rx * fx + p->ry * fy, g = p->g + p->gx * fx + p->gy * fy, b = p->b + p->bx * fx + p->by * fy;
                /* 8.7 bits; at the ends a little too much or too little is possible */
                int ir = (int) (r * 128.f), ig = (int) (g * 128.f), ib = (int) (b * 128.f);
                int dr = (int) lrintf(p->rx * 128.f), dg = (int) lrintf(p->gx * 128.f), db = (int) lrintf(p->bx * 128.f);
                int i = 0;
#ifdef __ARM_NEON
                if (abs(dr) < 7680 && abs(dg) < 7680 && abs(db) < 7680 && abs(ir) < 32768 && abs(ig) < 32768 && abs(ib) < 32768) {
                int16x8_t a = { ib, ig, ir, 0, ib + db, ig + dg, ir + dr, 0 }, st = { db * 2, dg * 2, dr * 2, 0, db * 2, dg * 2, dr * 2, 0 };
                int16x8_t a2 = vqaddq_s16(a, st);
                st = vaddq_s16(st, st);
                for (; i < n; i += 4) {
                    uint8x16_t k = vcombine_u8(vqshrun_n_s16(a, 7), vqshrun_n_s16(a2, 7));
                    if (fl & TEXTURE) {
                        uint8x16_t t = vreinterpretq_u8_u32(vld1q_u32(c + i));
                        uint8x16_t m = vcombine_u8(vqshrn_n_u16(vmull_u8(vget_low_u8(t), vget_low_u8(k)), 7), vqshrn_n_u16(vmull_u8(vget_high_u8(t), vget_high_u8(k)), 7));
                        vst1q_u32(c + i, vbslq_u32(vdupq_n_u32(0xFFFFFF), vreinterpretq_u32_u8(m), vreinterpretq_u32_u8(t)));
                    } else vst1q_u32(c + i, vbslq_u32(vdupq_n_u32(0xFFFFFF), vreinterpretq_u32_u8(k), vdupq_n_u32(0xFE000000u)));
                    a = vqaddq_s16(a, st);
                    a2 = vqaddq_s16(a2, st);
                }
                }
#endif
                for (; i < n; i++, ir += dr, ig += dg, ib += db) {
                    int kr = imin(imax(ir >> 7, 0), 255), kg = imin(imax(ig >> 7, 0), 255), kb = imin(imax(ib >> 7, 0), 255);
                    if (fl & TEXTURE) {
                        uint32_t t = c[i];
                        c[i] = (t & 0xFF000000u) | imin((t >> 16 & 255) * kr >> 7, 255) << 16 | imin((t >> 8 & 255) * kg >> 7, 255) << 8 | imin((t & 255) * kb >> 7, 255);
                    } else c[i] = 0xFE000000u | kr << 16 | kg << 8 | kb;
                }
            } else if (fl & TEXTURE) {
                if (p->color != 0x808080) {
#ifdef __ARM_NEON
                    uint8x8_t k = vreinterpret_u8_u32(vdup_n_u32(p->color));
                    for (int i = 0; i < n; i += 4) {
                        uint8x16_t t = vreinterpretq_u8_u32(vld1q_u32(c + i));
                        uint8x16_t m = vcombine_u8(vqshrn_n_u16(vmull_u8(vget_low_u8(t), k), 7), vqshrn_n_u16(vmull_u8(vget_high_u8(t), k), 7));
                        vst1q_u32(c + i, vbslq_u32(vdupq_n_u32(0xFFFFFF), vreinterpretq_u32_u8(m), vreinterpretq_u32_u8(t)));
                    }
#else
                    int kr = p->color >> 16 & 255, kg = p->color >> 8 & 255, kb = p->color & 255;
                    for (int i = 0; i < n; i++) {
                        uint32_t t = c[i];
                        c[i] = (t & 0xFF000000u) | imin((t >> 16 & 255) * kr >> 7, 255) << 16 | imin((t >> 8 & 255) * kg >> 7, 255) << 8 | imin((t & 255) * kb >> 7, 255);
                    }
#endif
                }
            } else for (int i = 0; i < n; i++) c[i] = 0xFE000000u | p->color;
        }

        if (unlikely_(fl & QUANT))
            for (int i = 0; i < n; i++) {
                int k = fl & DITHER ? pattern[y / S & 3][(x + i) / S & 3] : 0;
                int r = imin(imax((int) (c[i] >> 16 & 255) + k, 0), 255) >> 3, g = imin(imax((int) (c[i] >> 8 & 255) + k, 0), 255) >> 3, b = imin(imax((int) (c[i] & 255) + k, 0), 255) >> 3;
                c[i] = (c[i] & 0xFF000000u) | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
            }

        /* c: 0 above nothing, 0xFE solid, 0xFF solid or half transparent; without a texture everything is half */
        if (!(fl & HALF) && !p->check) {
            const int tex = fl & TEXTURE;
            int i = 0;
#ifdef __ARM_NEON
            const uint32x4_t set = vdupq_n_u32(p->set), low = vdupq_n_u32(0xFFFFFF), top = vdupq_n_u32(tex ? 0x80000000u : 0);
            for (; i + 4 <= n; i += 4) {
                uint32x4_t s = vld1q_u32(c + i), o = vtstq_u32(s, vdupq_n_u32(0x80000000u));
                uint32x4_t r = vorrq_u32(vorrq_u32(vandq_u32(s, low), set), vandq_u32(vshlq_n_u32(s, 7), top));
                vst1q_u32(d + i, tex ? vbslq_u32(o, r, vld1q_u32(d + i)) : r);
            }
#endif
            for (; i < n; i++) if (c[i] >> 31) d[i] = (c[i] & 0xFFFFFF) | p->set | (tex ? c[i] << 7 & 0x80000000u : 0);
        } else {
            const int tex = fl & TEXTURE, half = fl & HALF, mode = p->blend;
            int i = 0;
#ifdef __ARM_NEON
            const uint32x4_t set = vdupq_n_u32(p->set), low = vdupq_n_u32(0xFFFFFF), top = vdupq_n_u32(tex ? 0x80000000u : 0), chk = vdupq_n_u32(p->check);
            for (; i + 4 <= n; i += 4) {
                uint32x4_t s = vld1q_u32(c + i), b = vld1q_u32(d + i), o = vtstq_u32(s, vdupq_n_u32(0x80000000u));
                uint8x16_t s8 = vreinterpretq_u8_u32(s), b8 = vreinterpretq_u8_u32(b), m8;
                o = vbicq_u32(o, vtstq_u32(b, chk));
                m8 = mode == 0 ? vhaddq_u8(s8, b8) : mode == 1 ? vqaddq_u8(b8, s8) : mode == 2 ? vqsubq_u8(b8, s8) : vqaddq_u8(b8, vshrq_n_u8(s8, 2));
                uint32x4_t hm = !half ? vdupq_n_u32(0) : tex ? vtstq_u32(s, vdupq_n_u32(0x01000000u)) : vdupq_n_u32(~0u);
                uint32x4_t r = vbslq_u32(hm, vreinterpretq_u32_u8(m8), s);
                r = vorrq_u32(vorrq_u32(vandq_u32(r, low), set), vandq_u32(vshlq_n_u32(s, 7), top));
                vst1q_u32(d + i, vbslq_u32(o, r, b));
            }
#endif
            for (; i < n; i++) {
                uint32_t s = c[i], b = d[i], r = s;
                if (!(s >> 31) || (b & p->check)) continue;
                if (half && (!tex || (s & 0x01000000))) {
                    r = 0;
                    for (int k = 0; k < 24; k += 8) {
                        int f = s >> k & 255, q = b >> k & 255;
                        r |= (uint32_t) (mode == 0 ? (f + q) >> 1 : mode == 1 ? imin(f + q, 255) : mode == 2 ? imax(q - f, 0) : imin(q + (f >> 2), 255)) << k;
                    }
                }
                d[i] = (r & 0xFFFFFF) | p->set | (tex ? s << 7 & 0x80000000u : 0);
            }
        }
        x += n;
        d += n;
    }
}

/* Neighbours in space often do not have the same corners along their edge; with exact
   corners something from behind would show between them now and then. So they get this
   much larger all around. */
#define EDGE 0.4f

/* where the triangle is at this height */
static inline void
across(const prim_t *p, float y, float *lo, float *hi)
{
    float a = p->xa + (y - p->ya) * p->ac, b = y < p->yb ? p->xa + (y - p->ya) * p->ab : p->xb + (y - p->yb) * p->bc;
    if (a > b) { float t = a; a = b; b = t; }
    if (a < *lo) *lo = a;
    if (b > *hi) *hi = b;
}

/* what it has in this line */
static inline int
extent(const prim_t *p, int y, int *from, int *to)
{
    int x0 = p->cx0, x1 = p->cx1;
    if (!(p->flags & BOX)) {
        float lo = 1e9f, hi = -1e9f;
        if (p->flags & GROW) {
            float u = fmaxf(y - EDGE, p->ya), d = fminf(y + EDGE, p->yc);
            across(p, u, &lo, &hi);
            across(p, d, &lo, &hi);
            if (u < p->yb && d > p->yb) across(p, p->yb, &lo, &hi);
            lo -= EDGE; hi += EDGE;
        } else across(p, y, &lo, &hi);
        if (lo > x0) x0 = (int) ceilf(lo);
        if (hi < x1) x1 = (int) ceilf(hi);
    }
    *from = x0; *to = x1;
    return x0 < x1;
}

/* is every point of this part of the page drawn? */
static int
full(const page_t *p, int u0, int v0, int u1, int v1)
{
    for (int y = v0 >> 4; y <= v1 >> 4; y++)
        for (int x = u0 >> 4; x <= u1 >> 4; x++) if (p->holes[y >> 2] >> ((y & 3) * 16 + x) & 1) return 0;
    return 1;
}

/* Games draw from the back to the front, and much of it is covered again. So for each line
   first from the front to the back: what of each one stays to be seen? Only that is drawn
   then, from the back to the front as before; the result is the same, point for point. */
#define COVERS 8
typedef struct { unsigned short prim, x0, x1, left, right; } piece_t;

static void
strip(int from, int to)
{
    unsigned short in[PRIMS];
    piece_t  list[PRIMS * (COVERS + 1)];
    int      n = 0;
    for (int i = nprims - 1; i >= 0; i--) if (prims[i].y0 < to && prims[i].y1 > from) in[n++] = (unsigned short) i;
    for (int y = from; y < to; y++) {
        struct { int a, b; } cover[COVERS + 1];          /* in order, never touching */
        int covers = 0, pieces = 0;
        for (int k = 0; k < n; k++) {
            const prim_t *p = &prims[in[k]];
            int x0, x1;
            if (y < p->y0 || y >= p->y1 || !extent(p, y, &x0, &x1)) continue;
            int at = x0, first = covers, last = -1;      /* those it touches */
            for (int c = 0; c < covers; c++) {
                if (cover[c].b < x0) continue;
                if (cover[c].a > x1) break;
                if (first == covers) first = c;
                last = c;
                if (cover[c].a > at) list[pieces++] = (piece_t) { in[k], (unsigned short) at, (unsigned short) imin(cover[c].a, x1), (unsigned short) x0, (unsigned short) x1 };
                at = imax(at, cover[c].b);
            }
            if (at < x1) list[pieces++] = (piece_t) { in[k], (unsigned short) at, (unsigned short) x1, (unsigned short) x0, (unsigned short) x1 };
            if (!(p->flags & SOLID)) continue;
            if (last >= 0) {                            /* they become one */
                cover[first].a = imin(cover[first].a, x0);
                cover[first].b = imax(cover[last].b, x1);
                for (int c = last + 1; c < covers; c++) cover[c - last + first] = cover[c];
                covers -= last - first;
            } else if (covers < COVERS) {
                int c = covers++;
                for (; c > 0 && cover[c - 1].a > x1; c--) cover[c] = cover[c - 1];
                cover[c].a = x0; cover[c].b = x1;
            }
        }
        while (pieces--) span(&prims[list[pieces].prim], y, list[pieces].x0, list[pieces].x1, list[pieces].left, list[pieces].right);
    }
}

/* The picture is drawn in strips of 16 lines; each core takes the next one that is left.
   ticket: the first strip after the end above, the next one below; in one number, so
   that nobody mixes up two batches. */
#define STRIP 16
static uint64_t ticket;
static int      strips_left, helpers;

static int
one_strip(void)
{
    uint64_t t = __atomic_load_n(&ticket, __ATOMIC_RELAXED);
    if ((uint32_t) t >= t >> 32) return 0;
    t = __atomic_fetch_add(&ticket, 1, __ATOMIC_ACQ_REL);
    uint32_t s = (uint32_t) t;
    if (s >= t >> 32) return 0;
    strip(s * STRIP, (s + 1) * STRIP);
    if (__atomic_sub_fetch(&strips_left, 1, __ATOMIC_ACQ_REL) == 0) fine_wake();
    return 1;
}

static void
help(void *unused)
{
    (void) unused;
    for (;;) {
        while (!one_strip()) fine_wait();
        fine_turn();                                    /* this core has other work too */
    }
}

static void
run_batch(void)
{
    if (nprims) {
        int from = 1 << 30, to = 0;
        for (int i = 0; i < nprims; i++) { from = imin(from, prims[i].y0); to = imax(to, prims[i].y1); }
        if (helpers && work > 6000 && to - from > STRIP) {
            uint32_t a = from / STRIP, b = (to + STRIP - 1) / STRIP;
            __atomic_store_n(&strips_left, b - a, __ATOMIC_RELAXED);
            __atomic_store_n(&ticket, (uint64_t) b << 32 | a, __ATOMIC_RELEASE);
            fine_wake();
            while (one_strip()) ;
            while (__atomic_load_n(&strips_left, __ATOMIC_ACQUIRE)) fine_wait();
            fine_go();
        } else strip(from, to);
    }
    nprims = 0;
    work = 0;
    batch++;
}

static prim_t *
another(void)
{
    if (nprims == PRIMS) {
        run_batch();
        for (int i = 0; i < PAGES; i++) if (pages[i].batch == batch - 1) pages[i].batch = batch;       /* the one in use */
    }
    return &prims[nprims];
}

/* ---------------- commands ---------------- */

static void
set_ex(uint32_t w)
{
    int i = w >> 24 & 7;
    if (i == 3 || i == 4) if (ex[i] != w) area_changed();
    ex[i] = w;
    if (i == 3 || i == 4) {
        area.x0 = ex[3] & 1023; area.y0 = ex[3] >> 10 & 511;
        area.x1 = (ex[4] & 1023) + 1; area.y1 = (ex[4] >> 10 & 511) + 1;
    }
    if (i == 5) { ofs_x = (int32_t) (w << 21) >> 21; ofs_y = (int32_t) (w << 10) >> 21; }
}

void fine_ecmds(const uint32_t *e) { if (fine_on) for (int i = 1; i < 7; i++) set_ex((e[i] & 0xFFFFFF) | (0xE0u + i) << 24); }

/* what is the same for polygons, lines and boxes; flags of the command are in cmd */
static void
common(prim_t *p, int cmd)
{
    p->blend = ex[1] >> 5 & 3;
    p->set   = ex[6] & 1 ? 0x80000000u : 0;
    p->check = ex[6] & 2 ? 0x80000000u : 0;
    if (cmd & 2) p->flags |= HALF;
    if (p->flags & HALF || p->check) p->flags &= ~SOLID;
    if (!cfg.colors) p->flags |= QUANT | (cfg.dither && (ex[1] & 0x200) && !(p->flags & BOX) && (p->flags & (SHADED | TEXTURE)) && !((p->flags & RAW)) ? DITHER : 0);
}

static void
window(prim_t *p)
{
    unsigned w = ex[2] & 0xFFFFF;
    if (!w) return;
    unsigned mu = (w & 31) * 8, mv = (w >> 5 & 31) * 8, ou = (w >> 10 & 31) * 8, ov = (w >> 15 & 31) * 8;
    p->flags |= WINDOW;
    p->uand = ~mu; p->uor = ou & mu;
    p->vand = ~mv; p->vor = ov & mv;
}

static inline uint32_t bgr(uint32_t c) { return (c & 255) << 16 | (c & 0xFF00) | (c >> 16 & 255); }

typedef struct { float x, y, r, g, b, u, v, q; } pt;
typedef struct { double x, y, w, r, g, b, u, v; } sp;   /* a corner in space: on the screen at x / w, y / w */


static void
triangle(const prim_t *base, const pt *a, const pt *b, const pt *c)
{
    float ymin = fminf(a->y, fminf(b->y, c->y)), ymax = fmaxf(a->y, fmaxf(b->y, c->y));
    float xmin = fminf(a->x, fminf(b->x, c->x)), xmax = fmaxf(a->x, fmaxf(b->x, c->x));
    if (xmax - xmin >= 1024.f * S || ymax - ymin >= 512.f * S) return;
    float dx1 = b->x - a->x, dy1 = b->y - a->y, dx2 = c->x - a->x, dy2 = c->y - a->y, det = dx1 * dy2 - dx2 * dy1;
    if (fabsf(det) < 1e-3f) return;
    int y0 = imax((int) ceilf(ymin), area.y0 * S), y1 = imin((int) ceilf(ymax), area.y1 * S);
    int x0 = imax((int) ceilf(xmin), area.x0 * S), x1 = imin((int) ceilf(xmax), area.x1 * S);
    if (y0 >= y1 || x0 >= x1) return;
    prim_t *p = another();
    *p = *base;
    if (p->flags & GROW) {
        y0 = imax((int) ceilf(ymin - EDGE), area.y0 * S); y1 = imin((int) ceilf(ymax + EDGE), area.y1 * S);
        x0 = imax((int) ceilf(xmin - EDGE), area.x0 * S); x1 = imin((int) ceilf(xmax + EDGE), area.x1 * S);
    }
    p->y0 = y0; p->y1 = y1; p->cx0 = x0; p->cx1 = x1;
    const pt *t = a, *m = b, *l = c, *h;                /* from the highest to the lowest */
    if (m->y < t->y || (m->y == t->y && m->x < t->x)) { h = t; t = m; m = h; }
    if (l->y < t->y || (l->y == t->y && l->x < t->x)) { h = t; t = l; l = h; }
    if (l->y < m->y || (l->y == m->y && l->x < m->x)) { h = m; m = l; l = h; }
    p->ya = t->y; p->yb = m->y; p->yc = l->y; p->xa = t->x; p->xb = m->x;
    p->ac = l->y > t->y ? (l->x - t->x) / (l->y - t->y) : 0;
    p->ab = m->y > t->y ? (m->x - t->x) / (m->y - t->y) : 0;
    p->bc = l->y > m->y ? (l->x - m->x) / (l->y - m->y) : 0;
    p->ox = a->x; p->oy = a->y;
    float k = 1.f / det;
#define PLANE(f, fx, fy, F) { float d1 = b->F - a->F, d2 = c->F - a->F; p->f = a->F; p->fx = (d1 * dy2 - d2 * dy1) * k; p->fy = (d2 * dx1 - d1 * dx2) * k; }
    if (p->flags & SHADED) {
        PLANE(r, rx, ry, r) PLANE(g, gx, gy, g) PLANE(b, bx, by, b)
        /* a needle: the colours would run away beside it */
        if (fabsf(p->rx) + fabsf(p->gx) + fabsf(p->bx) > 700) p->rx = p->gx = p->bx = 0;
    }
    if (p->flags & TEXTURE) {
        PLANE(u, ux, uy, u) PLANE(v, vx, vy, v)
        if (p->flags & DEPTH) PLANE(q, qx, qy, q)
        if (p->flags & SMOOTH) {                        /* the middle of a point */
            p->u += (p->ux + p->uy) * 0.5f; p->v += (p->vx + p->vy) * 0.5f;
            if (p->flags & DEPTH) p->q += (p->qx + p->qy) * 0.5f;
        } else {                                        /* as the console rounds; q is about 1 .. 0 there */
            float o = 0.5f / S;
            if (p->flags & DEPTH) { p->u += p->q * o; p->ux += p->qx * o; p->uy += p->qy * o; p->v += p->q * o; p->vx += p->qx * o; p->vy += p->qy * o; }
            else { p->u += o; p->v += o; }
        }
    }
    work += fabsf(det) * 0.5f;
    nprims++;
    area.dirty = 1;
}

/* A triangle that reaches behind the eye or far out of the picture: cut off what cannot be
   seen, with depth, so that the texture stays where it belongs. */
static void
cut_triangle(const prim_t *base, const sp *a, const sp *b, const sp *c)
{
    sp  v[2][12] = { { *a, *b, *c } };
    int n = 3, k = 0;
    const double x0 = area.x0 - ofs_x - 4, x1 = area.x1 - ofs_x + 4, y0 = area.y0 - ofs_y - 4, y1 = area.y1 - ofs_y + 4;
    for (int side = 0; side < 5; side++, k ^= 1) {
        double d[12];
        int    m = 0;
        for (int i = 0; i < n; i++) {
            const sp *p = &v[k][i];
            d[i] = side == 0 ? p->w - 1 : side == 1 ? p->x - x0 * p->w : side == 2 ? x1 * p->w - p->x : side == 3 ? p->y - y0 * p->w : y1 * p->w - p->y;
        }
        for (int i = 0; i < n; i++) {
            int j = i + 1 < n ? i + 1 : 0;
            const sp *p = &v[k][i], *q = &v[k][j];
            if (d[i] >= 0) v[k ^ 1][m++] = *p;
            if ((d[i] >= 0) != (d[j] >= 0)) {
                if (d[i] < 0) { const sp *t = p; p = q; q = t; }        /* always from the inside: neighbours get the same point */
                double f = d[i] < 0 ? d[j] / (d[j] - d[i]) : d[i] / (d[i] - d[j]);
                sp *o = &v[k ^ 1][m++];
                for (int e = 0; e < 8; e++) ((double *) o)[e] = ((const double *) p)[e] + (((const double *) q)[e] - ((const double *) p)[e]) * f;
            }
        }
        n = m;
        if (n < 3) return;
    }
    double near = 1e30;
    pt     o[12];
    for (int i = 0; i < n; i++) if (v[k][i].w < near) near = v[k][i].w;
    for (int i = 0; i < n; i++) {
        const sp *p = &v[k][i];
        float q = (float) (near / p->w);
        o[i] = (pt) { (float) ((p->x / p->w + ofs_x) * S), (float) ((p->y / p->w + ofs_y) * S), (float) p->r, (float) p->g, (float) p->b, (float) p->u * q, (float) p->v * q, q };
    }
    for (int i = 1; i + 1 < n; i++) triangle(base, &o[0], &o[i], &o[i + 1]);
}

/* Four corners with a texture that are no parallelogram (a rock, a slope): the console draws
   two triangles, and a line in the texture has a bend where they meet. Many games divide such
   a surface when it comes near, into 4 and then 16, and each time the bends are elsewhere: the
   texture creeps over the surface as one walks. So it is divided here, always and as finely as
   needed; that is what the division of the game leads to, however far it goes. */
static double
side_of(const sp *a, const sp *b, const sp *c)
{
    return a->x * (b->y * c->w - c->y * b->w) + b->x * (c->y * a->w - a->y * c->w) + c->x * (a->y * b->w - b->y * a->w);
}

#define PARTS 8
static int
parts(const sp *s)                                      /* into how many along each side? */
{
    double w = (s[0].w + s[1].w + s[2].w + s[3].w) / 4, least = w / 4;
    for (int i = 0; i < 4; i++) if (s[i].w > least && s[i].w < w) w = s[i].w;
    if (w < 1) w = 1;
    const double mx = (s[0].x + s[1].x + s[2].x + s[3].x) / 4 / w, my = (s[0].y + s[1].y + s[2].y + s[3].y) / 4 / w;
#define SKEW(e) (s[0].e + s[3].e - s[1].e - s[2].e)
    double dw = SKEW(w), dx = (fabs(SKEW(x)) + fabs(mx * dw)) / w, dy = (fabs(SKEW(y)) + fabs(my * dw)) / w;
    double du = fabs(SKEW(u)) + fabs(SKEW(v)), far = dx + dy;
    if (du > 1.5) {                                     /* the same in the texture; 1 comes from rounding */
        double tu = fabs(s[3].u - s[0].u) + fabs(s[3].v - s[0].v) + fabs(s[2].u - s[1].u) + fabs(s[2].v - s[1].v);
        double tx = fabs(s[3].x - s[0].x) + fabs(s[3].y - s[0].y) + fabs(s[2].x - s[1].x) + fabs(s[2].y - s[1].y);
        far += du * tx / w / (tu > 1 ? tu : 1);
    }
#undef SKEW
    far *= S / 4.;                                      /* so far off, in points, is the middle */
    if (far < 0.75) return 1;
    /* only if it is not folded: all four halves show the same side */
    double a = side_of(&s[0], &s[1], &s[2]), b = side_of(&s[1], &s[3], &s[2]), c = side_of(&s[0], &s[1], &s[3]), d = side_of(&s[0], &s[3], &s[2]);
    if (!((a > 0 && b > 0 && c > 0 && d > 0) || (a < 0 && b < 0 && c < 0 && d < 0))) return 1;
    int n = 2;
    while (n < PARTS && far > 0.75 * n * n) n++;
    return n;
}

static void
divided(const prim_t *base, const sp *s, int n, int cut)
{
    sp    g[PARTS + 1][PARTS + 1];
    pt    o[PARTS + 1][PARTS + 1];
    double near = fmin(fmin(s[0].w, s[1].w), fmin(s[2].w, s[3].w));
    for (int j = 0; j <= n; j++)
        for (int i = 0; i <= n; i++) {
            const double a = (double) i / n, b = (double) j / n, k[4] = { (1 - a) * (1 - b), a * (1 - b), (1 - a) * b, a * b };
            sp *p = &g[j][i];
            for (int e = 0; e < 8; e++) {
                ((double *) p)[e] = 0;
                for (int c = 0; c < 4; c++) ((double *) p)[e] += k[c] * ((const double *) &s[c])[e];
            }
            if (cut) continue;
            float q = (float) (near / p->w);
            o[j][i] = (pt) { (float) ((p->x / p->w + ofs_x) * S), (float) ((p->y / p->w + ofs_y) * S), (float) p->r, (float) p->g, (float) p->b, (float) p->u * q, (float) p->v * q, q };
        }
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (cut) {
                cut_triangle(base, &g[j][i], &g[j][i + 1], &g[j + 1][i]);
                cut_triangle(base, &g[j][i + 1], &g[j + 1][i], &g[j + 1][i + 1]);
            } else {
                triangle(base, &o[j][i], &o[j][i + 1], &o[j + 1][i]);
                triangle(base, &o[j][i + 1], &o[j + 1][i], &o[j + 1][i + 1]);
            }
}

static void
polygon(const uint32_t *list, int cmd, int pos)
{
    unsigned char at[4];
    int n = corner_words(cmd, at), tex = cmd & 4, shaded = cmd & 16, xi[4], yi[4], known = 0, u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    pt  v[4];
    float z[4], px[4], py[4], zmin = 1e30f;
    sp    s[4];
    float tu[4], tv[4];
    struct { float x, y; } flat[4];
    int   space = 0, all = 0;
    prim_t base;
    memset(&base, 0, offsetof(prim_t, ya));
    base.color = bgr(list[0]);
    if (tex) {
        base.flags |= TEXTURE;
        if (cmd & 1) base.flags |= RAW;
        ex[1] = (ex[1] & ~0x1FFu) | (list[at[1] + 1] >> 16 & 0x1FF);
    }
    if (shaded) base.flags |= SHADED;

    for (int i = 0; i < n; i++) {
        uint32_t p = list[at[i]];
        xi[i] = (int32_t) (p << 21) >> 21;
        yi[i] = (int32_t) (p << 5) >> 21;
        const exact_t *e = pos >= 0 ? &exact[(pos + at[i]) & (QUEUE - 1)] : NULL;
        float x = xi[i], y = yi[i];
        z[i] = e ? e->z : 0;
        if (z[i] != 0) {
            all++;
            s[i].w = z[i] > 0 ? z[i] : z[i] + FINE_SPACE;
            s[i].x = z[i] > 0 ? (double) e->x * z[i] : e->x;
            s[i].y = z[i] > 0 ? (double) e->y * z[i] : e->y;
        }
        if (z[i] < 0) {
            space = 1;
            /* if it cannot be cut in space, because not all of them are known: on the screen as far as it goes */
            float w = z[i] + FINE_SPACE;
            z[i] = w >= 1 && fabsf(e->x) < 16000 * w && fabsf(e->y) < 16000 * w ? w : 0;
            if (z[i] > 0) { flat[i].x = e->x / w; flat[i].y = e->y / w; }
        } else if (e) { flat[i].x = e->x; flat[i].y = e->y; }
        if (z[i] > 0) {
            known++;
            if (z[i] < zmin) zmin = z[i];
            if (cfg.steady) { x = flat[i].x; y = flat[i].y; }
        }
        px[i] = x; py[i] = y;
    }
    for (int i = 0; i < n; i++) {
        uint32_t c = i && shaded ? list[at[i] - 1] : list[0];
        float x = px[i], y = py[i];
        /* the console cuts off what is behind the point: on average this was half of one */
        if (cfg.steady && known >= 2 && !(z[i] > 0)) { x += .5f; y += .5f; }
        v[i].x = (x + ofs_x) * S;
        v[i].y = (y + ofs_y) * S;
        v[i].r = c & 255; v[i].g = c >> 8 & 255; v[i].b = c >> 16 & 255;
        v[i].q = 1;
        if (tex) {
            int a = list[at[i] + 1] & 255, b = list[at[i] + 1] >> 8 & 255;
            u0 = imin(u0, a); u1 = imax(u1, a); v0 = imin(v0, b); v1 = imax(v1, b);
            const exact_t *e = pos >= 0 && cfg.steady == 2 ? &exact[(pos + at[i]) & (QUEUE - 1)] : NULL;
            if (e && !i && e->box) { u0 = e->box & 255; u1 = e->box >> 8 & 255; v0 = e->box >> 16 & 255; v1 = e->box >> 24; }
            v[i].u = tu[i] = e ? a + e->u : a; v[i].v = tv[i] = e ? b + e->v : b;
        }
    }
    /* one corner of a flat surface is missing: the others say how deep it lies there */
    if (tex && cfg.steady == 2 && n == 4 && known == 3) {
        int m = 0;
        while (z[m] > 0) m++;
        const int a = (m + 1) & 3, b = (m + 2) & 3, c = (m + 3) & 3;
        float bx = v[b].x - v[a].x, by = v[b].y - v[a].y, cx = v[c].x - v[a].x, cy = v[c].y - v[a].y;
        float px_ = v[m].x - v[a].x, py_ = v[m].y - v[a].y, det = bx * cy - by * cx;
        if (fabsf(det) > 4.f) {
            float s = (px_ * cy - py_ * cx) / det, t = (bx * py_ - by * px_) / det;
            float q = 1 / z[a] + s * (1 / z[b] - 1 / z[a]) + t * (1 / z[c] - 1 / z[a]), most = 1 / zmin;
            if (q > most * 0.02f && q < most * 8.f) { z[m] = 1 / q; zmin = fminf(zmin, z[m]); known = 4; }
        }
    }
    /* as the console: too large is not drawn (its own numbers count) */
    int ok[2] = { 1, n == 4 }, large = 0;
    for (int t = 0; t < 2; t++) {
        int a = t, b = t + 1, c = t + 2;
        if (!ok[t]) continue;
        if (imax(xi[a], imax(xi[b], xi[c])) - imin(xi[a], imin(xi[b], xi[c])) >= 1024
            || imax(yi[a], imax(yi[b], yi[c])) - imin(yi[a], imin(yi[b], yi[c])) >= 512) { ok[t] = 0; large = 1; }
    }
    /* Everything is known of it: then it is neither bent nor, for being too large, left out,
       which shows as a black flash. */
    const int cut = cfg.steady == 2 && all == n && (space || large);
    if (!cut && !ok[0] && !ok[1]) return;

    if (tex) {
        if (cfg.smooth == 2 || (cfg.smooth == 1 && (known >= 2 || cut))) base.flags |= SMOOTH;
        if (cut) base.flags |= DEPTH;
        else if (cfg.steady == 2 && known == n) {
            int differ = 0;
            for (int i = 0; i < n; i++) differ |= z[i] > zmin * 1.001f;
            if (differ) {
                base.flags |= DEPTH;
                for (int i = 0; i < n; i++) { v[i].q = zmin / z[i]; v[i].u *= v[i].q; v[i].v *= v[i].q; }
            }
        }
        window(&base);
        base.umin = u0; base.umax = u1; base.vmin = v0; base.vmax = v1;
        page_t *pg = page_of(ex[1], list[at[0] + 1] >> 16);
        if (base.flags & WINDOW) need(pg, 0, 0, 255, 255); else need(pg, u0, v0, u1, v1);
        base.tex = pg->pixels;
        if (!(base.flags & WINDOW) && full(pg, u0, v0, u1, v1)) base.flags |= SOLID;
    } else base.flags |= SOLID;
    common(&base, cmd);
    if (cfg.steady && (known >= 2 || cut) && !(base.flags & HALF)) base.flags |= GROW;
    const int skew = tex && n == 4 && all == 4 && cfg.steady == 2;
    if (cut || skew)
        for (int i = 0; i < n; i++) {
            s[i].r = v[i].r; s[i].g = v[i].g; s[i].b = v[i].b;
            s[i].u = tex ? tu[i] : 0; s[i].v = tex ? tv[i] : 0;
        }
    if (skew) {
        int m = parts(s);
        if (m > 1) { base.flags |= DEPTH; divided(&base, s, m, cut); return; }
    }
    if (cut) {
        cut_triangle(&base, &s[0], &s[1], &s[2]);
        if (n == 4) cut_triangle(&base, &s[1], &s[2], &s[3]);
        return;
    }
    if (ok[0]) triangle(&base, &v[0], &v[1], &v[2]);
    if (ok[1]) triangle(&base, &v[1], &v[2], &v[3]);
}

static void
box(int x, int y, int w, int h, int cmd, const uint32_t *list, uint32_t uv, int tex)
{
    (void) list;
    int x0 = imax(x, area.x0), y0 = imax(y, area.y0), x1 = imin(x + w, area.x1), y1 = imin(y + h, area.y1);
    if (x0 >= x1 || y0 >= y1) return;
    page_t *pg = tex ? page_of(ex[1], uv >> 16) : NULL;
    prim_t *p = another();
    memset(p, 0, sizeof *p);
    p->flags = BOX;
    p->color = bgr(list[0]);
    if (tex) {
        int u = uv & 255, v = uv >> 8 & 255;
        p->flags |= TEXTURE | (cmd & 1 ? RAW : 0);
        if (cfg.smooth == 2) p->flags |= SMOOTH;
        window(p);
        p->umin = p->vmin = 0;
        p->umax = p->vmax = 1023;
        if (p->flags & WINDOW || u + w > 256 || v + h > 256) {
            need(pg, 0, 0, 255, 255);
            if (p->flags & SMOOTH && !(p->flags & WINDOW)) p->flags &= ~SMOOTH;
        } else { need(pg, u, v, u + w - 1, v + h - 1); p->umin = u; p->umax = u + w - 1; p->vmin = v; p->vmax = v + h - 1; if (full(pg, u, v, u + w - 1, v + h - 1)) p->flags |= SOLID; }
        p->tex = pg->pixels;
        p->u = u; p->v = v;
        p->ux = p->vy = 1.f / S;
        if (p->flags & SMOOTH) { p->u += 0.5f / S; p->v += 0.5f / S; }
    } else p->flags |= SOLID;
    common(p, cmd);
    p->ox = x * S; p->oy = y * S;
    p->cx0 = x0 * S; p->cx1 = x1 * S; p->y0 = y0 * S; p->y1 = y1 * S;
    work += (float) (p->cx1 - p->cx0) * (p->y1 - p->y0);
    nprims++;
    area.dirty = 1;
}

/* as wide as a point of the console */
static void
line(uint32_t pa, uint32_t ca, uint32_t pb, uint32_t cb, int cmd)
{
    int xa = (int32_t) (pa << 21) >> 21, ya = (int32_t) (pa << 5) >> 21, xb = (int32_t) (pb << 21) >> 21, yb = (int32_t) (pb << 5) >> 21;
    int dx = abs(xb - xa), dy = abs(yb - ya);
    if (dx >= 1024 || dy >= 512) return;
    prim_t base;
    memset(&base, 0, offsetof(prim_t, ya));
    base.color = bgr(ca);
    if ((ca ^ cb) & 0xFFFFFF) base.flags |= SHADED;
    common(&base, cmd);
    base.flags &= ~DITHER;
    if (dx == 0 && dy == 0) { box(xa + ofs_x, ya + ofs_y, 1, 1, cmd & 2, &ca, 0, 0); return; }
    if (dx >= dy ? xb < xa : yb < ya) { int t = xa; xa = xb; xb = t; t = ya; ya = yb; yb = t; uint32_t c = ca; ca = cb; cb = c; }
    pt v[4];
    float x0 = (xa + ofs_x) * S, y0 = (ya + ofs_y) * S, x1 = (xb + ofs_x) * S, y1 = (yb + ofs_y) * S;
    if (dx >= dy) {                                     /* one point of the console high */
        float k = (y1 - y0) / (x1 - x0) * S;
        x1 += S; y1 += k;
        v[0].x = x0; v[0].y = y0; v[1].x = x1; v[1].y = y1; v[2].x = x0; v[2].y = y0 + S; v[3].x = x1; v[3].y = y1 + S;
    } else {
        float k = (x1 - x0) / (y1 - y0) * S;
        y1 += S; x1 += k;
        v[0].x = x0; v[0].y = y0; v[1].x = x1; v[1].y = y1; v[2].x = x0 + S; v[2].y = y0; v[3].x = x1 + S; v[3].y = y1;
    }
    for (int i = 0; i < 4; i++) {
        uint32_t c = i & 1 ? cb : ca;
        v[i].r = c & 255; v[i].g = c >> 8 & 255; v[i].b = c >> 16 & 255;
    }
    triangle(&base, &v[0], &v[1], &v[2]);
    triangle(&base, &v[1], &v[2], &v[3]);
}

void
fine_list(const uint32_t *list, int words, int pos)
{
    if (!fine_on) return;
    for (int i = 0; i < words; ) {
        const uint32_t *l = list + i;
        int cmd = l[0] >> 24, len = words_of(l, words - i);
        if (i + len > words) break;
        switch (cmd) {
            case 0x02: {
                int x = l[1] & 0x3F0, y = l[1] >> 16 & 511, w = ((l[2] & 1023) + 15) & ~15, h = l[2] >> 16 & 511;
                run_batch();
                uint32_t c = bgr(l[0]);
                if (!cfg.colors) c = (c & 0xF8F8F8) | (c >> 5 & 0x070707);
                for (int j = 0; j < h; j++)
                    for (int k = 0; k < S; k++) {
                        uint32_t *d = shadow + (size_t) (((y + j) & 511) * S + k) * VW * S;
                        for (int a = x; a < x + w; ) {
                            int b = a & 1023, m = imin(1024 - b, x + w - a);
                            for (int q = 0; q < m * S; q++) d[b * S + q] = c;
                            a += m;
                        }
                    }
                changed(x, y, w, h);
                break;
            }
            case 0x20 ... 0x3f: polygon(l, cmd, pos < 0 ? -1 : pos + i); break;
            case 0x40 ... 0x47: line(l[1], l[0], l[2], l[0], cmd); break;
            case 0x50 ... 0x57: line(l[1], l[0], l[3], l[2], cmd); break;
            case 0x48 ... 0x4f: for (int k = 2; k < len - 1; k++) line(l[k - 1], l[0], l[k], l[0], cmd); break;
            case 0x58 ... 0x5f: for (int k = 3; k < len - 1 && k < len; k += 2) line(l[k - 2], l[k - 3], l[k], l[k - 1], cmd); break;
            case 0x60 ... 0x7f: {
                static const short size[4] = { 0, 1, 8, 16 };
                int tex = cmd & 4, k = cmd >> 3 & 3, w = size[k], h = w;
                if (!k) { uint32_t s = l[tex ? 3 : 2]; w = s & 1023; h = s >> 16 & 511; }
                int x = (int32_t) (l[1] << 21) >> 21, y = (int32_t) (l[1] << 5) >> 21;
                x = (int32_t) ((uint32_t) (x + ofs_x) << 21) >> 21;
                y = (int32_t) ((uint32_t) (y + ofs_y) << 21) >> 21;
                box(x, y, w, h, cmd, l, tex ? l[2] : 0, tex);
                break;
            }
            case 0xe1 ... 0xe6: set_ex(l[0]); break;
        }
        i += len;
    }
    run_batch();
}

/* ---------------- the video memory changes otherwise ---------------- */

void
fine_upload(int x, int y, int w, int h)
{
    if (!fine_on || fine_copying) return;
    run_batch();
    changed(x, y, w, h);
    for (int j = 0; j < h; j++) {
        const uint16_t *s = vram + ((y + j) & 511) * VW;
        uint32_t *d = shadow + (size_t) ((y + j) & 511) * S * VW * S;
        for (int i = x; i < x + w; ) {
            int a = i & 1023, m = imin(1024 - a, x + w - i);
            uint32_t *o = d + a * S;
            if (S == 1) for (int k = 0; k < m; k++) o[k] = wide(s[a + k]);
            else if (S == 2) for (int k = 0; k < m; k++) o[k * 2] = o[k * 2 + 1] = wide(s[a + k]);
            else for (int k = 0; k < m; k++) { uint32_t c = wide(s[a + k]); for (int q = 0; q < S; q++) *o++ = c; }
            for (int k = 1; k < S; k++) memcpy(d + (size_t) k * VW * S + a * S, d + a * S, m * S * 4);
            i += m;
        }
    }
}

void
fine_copy(int sx, int sy, int dx, int dy, int w, int h, int set_mask)
{
    if (!fine_on) return;
    run_batch();
    static uint32_t row[VW * 4];
    int P = VW * S;
    for (int j = 0; j < h * S; j++) {
        const uint32_t *s = shadow + (size_t) ((sy * S + j) % (VH * S)) * P;
        uint32_t *d = shadow + (size_t) ((dy * S + j) % (VH * S)) * P;
        if (sx + w <= VW && dx + w <= VW) {
            memmove(d + dx * S, s + sx * S, w * S * 4);
            if (set_mask) for (int i = dx * S; i < (dx + w) * S; i++) d[i] |= 0x80000000u;
        } else {
            for (int i = 0; i < w * S; i++) row[i] = s[(sx * S + i) % P] | (set_mask ? 0x80000000u : 0);
            for (int i = 0; i < w * S; i++) d[(dx * S + i) % P] = row[i];
        }
    }
    changed(dx, dy, w, h);
}

/* ---------------- to the monitor ---------------- */

int
fine_show(int src_x, int src_y, int x, int y, int w, int h, int w_out, int h_out)
{
    static uint32_t *whole;
    static size_t    size;
    if (!fine_on) return 0;
    fine_lines = h_out;
    int P = VW * S, D = w_out * S <= 2048 && h_out * S <= 1200 ? 1 : S == 3 ? 3 : 2;      /* too large for the monitor: averages */
    if (D == 1 && x == 0 && y == 0 && w == w_out && h == h_out && src_x + w <= VW && src_y + h <= VH) {
        fine_picture(shadow + (size_t) src_y * S * P + src_x * S, P, w * S, h * S);
        return fine_shown = 1;
    }
    int ow = w_out * S / D, oh = h_out * S / D;
    if ((size_t) ow * oh > size) { free(whole); size = (size_t) ow * oh; whole = malloc(size * 4); }
    if (!whole) { size = 0; return 0; }
    if (w < w_out || h < h_out) memset(whole, 0, (size_t) ow * oh * 4);
    w = imin(w, w_out - x);
    h = imin(h, h_out - y);
    for (int j = 0; j < h * S / D; j++) {
        uint32_t *o = whole + (size_t) (y * S / D + j) * ow + x * S / D;
        const uint32_t *s = shadow + (size_t) ((src_y * S + j * D) % (VH * S)) * P;
        if (D == 1)
            for (int i = 0; i < w * S; ) {
                int a = (src_x * S + i) % P, m = imin(P - a, w * S - i);
                memcpy(o + i, s + a, m * 4);
                i += m;
            }
        else
            for (int i = 0; i < w * S / D; i++) {
                const uint32_t *q = s + (src_x * S + i * D) % P;
                uint32_t rb = 0, g = 0;
                for (int k = 0; k < D; k++) for (int m = 0; m < D; m++) { uint32_t c = q[(size_t) k * P + m]; rb += c & 0xFF00FF; g += c >> 8 & 255; }
                if (D == 2) o[i] = (rb >> 2 & 0xFF00FF) | (g >> 2) << 8;
                else o[i] = (rb >> 16) / 9 << 16 | (g / 9) << 8 | (rb & 0xFFFF) / 9;
            }
    }
    fine_picture(whole, ow, ow, oh);
    return fine_shown = 1;
}

/* ---------------- start ---------------- */

static void *
aligned(size_t n, void **mem)
{
    *mem = malloc(n + 64);
    return *mem ? (void *) (((uintptr_t) *mem + 63) & ~(uintptr_t) 63) : NULL;
}

void
fine_setup(const fine_config *c, uint16_t *v)
{
    static void *page_raw;
    int want = v ? imin(imax(c->scale, 0), 4) : 0;
    if (nprims) run_batch();
    fine_on = fine_deep = trust = 0;
    fine_shown = 0;
    if (want != S || !want) { free(shadow_mem); shadow_mem = NULL; shadow = NULL; }
    cfg = *c;
    vram = v;
    S = want;
    if (!want) return;
    if (!shadow) shadow = aligned((size_t) VW * VH * S * S * 4, &shadow_mem);
    if (!corners) corners = calloc(SETS, sizeof *corners);
    if (!stored)  stored  = calloc((RAM + SMALL) / 4, sizeof *stored);
    if (!exact)   exact   = calloc(QUEUE, sizeof *exact);
    part_tables();
    if (!prims)   prims   = malloc(PRIMS * sizeof *prims);
    if (!page_mem) {
        page_mem = aligned((size_t) PAGES * 65536 * 4, &page_raw);
        for (int i = 0; i < PAGES && page_mem; i++) pages[i].pixels = page_mem + (size_t) i * 65536;
        for (int i = 1; i < 256; i++) unmul[i] = (uint16_t) (254 * 256 / i);
    }
    if (!shadow || !corners || !stored || !exact || !prims || !page_mem) { S = 0; return; }
    for (int i = 0; i < PAGES; i++) pages[i].key = pages[i].used = pages[i].batch = 0;
    memset(hash, -1, sizeof hash);
    memset(exact, 0, QUEUE * sizeof *exact);
    if (!helpers) helpers = fine_helper(help);
    fine_on = 1;
    fine_deep = cfg.steady == 2 && trust > 1000;
    area.dirty = 0;
    fine_upload(0, 0, VW, VH);
}
