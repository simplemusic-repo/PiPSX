/*
 * fine_gte.c -- the corners as the GTE has them before it rounds, for fine.c.
 * new_dynarec/assem_arm64.c calls these for RTPS and RTPT. GPL 3.
 */
#include "libpcsxcore/r3000a.h"
#include "libpcsxcore/gte.h"
#include "libpcsxcore/gte_arm64.h"
#include "fine.h"

static struct { s32 xy; float x, y, z; } last[4];       /* what belongs to SXY0..2 */

static void
exact(const psxCP2Regs *regs, u32 code)
{
    const s16 *m  = (const s16 *) regs->CP2C.r;         /* the matrix: 9 numbers in a row */
    const s32 *tr = (const s32 *) &regs->CP2C.r[5];
    int   n = (code & 63) == GTEOP_RTPT ? 3 : 1;
    float h = regs->CP2C.p[26].w.l;
    fine_ram = (const char *) psxRegs.ptrs.psxM;
    float ox = (s32) regs->CP2C.r[24] / 65536.f, oy = (s32) regs->CP2C.r[25] / 65536.f;
    int   sure = 0, beyond = 0;
    if (n == 1) { last[0] = last[1]; last[1] = last[2]; }
    for (int i = 0; i < n; i++) {
        int t = n == 3 ? i : 2;
        last[t].z = 0;
        if (!(code & 1 << 19)) continue;                /* without the usual shift: not for the screen */
        int x = regs->CP2D.p[i * 2].sw.l, y = regs->CP2D.p[i * 2].sw.h, z = regs->CP2D.p[i * 2 + 1].sw.l;
        const PAIR *out = &regs->CP2D.p[n == 3 ? 12 + i : 14];
        int   sx = out->sw.l, sy = out->sw.h;
        float c = (float) ((s64) tr[2] * 4096 + (s64) m[6] * x + (s64) m[7] * y + (s64) m[8] * z) * (1 / 4096.f);
        /* Behind the eye, very near, or far outside of the screen: the console cuts it off, and
           textures are bent. fine.c gets it as it is in space and cuts the polygon itself. */
        int   cut = c * 2 <= h || sx <= -1024 || sx >= 1023 || sy <= -1024 || sy >= 1023;
        float a = (float) ((s64) tr[0] * 4096 + (s64) m[0] * x + (s64) m[1] * y + (s64) m[2] * z) * (1 / 4096.f);
        float b = (float) ((s64) tr[1] * 4096 + (s64) m[3] * x + (s64) m[4] * y + (s64) m[5] * z) * (1 / 4096.f);
        if (cut) {
            if (c < -100000.f || c > 100000.f) continue;
            last[t].xy = (s32) regs->CP2D.r[n == 3 ? 12 + i : 14];
            last[t].x = a * h + ox * c; last[t].y = b * h + oy * c; last[t].z = c - FINE_SPACE;
            sure++; beyond = 1;
            continue;
        }
        float k = h / c, fx = ox + a * k, fy = oy + b * k;
        /* The console also cuts off the depth: near the eye and far from the middle that is
           more than one point. */
        float dx = __builtin_fabsf(a * k) / c * 1.1f, dy = __builtin_fabsf(b * k) / c * 1.1f;
        if (fx < sx - 1.f - dx || fx > sx + 2.f + dx || fy < sy - 1.f - dy || fy > sy + 2.f + dy) continue;         /* it was cut off somewhere */
        last[t].xy = (s32) regs->CP2D.r[n == 3 ? 12 + i : 14]; last[t].x = fx; last[t].y = fy; last[t].z = c;
        fine_vertex(sx, sy, fx, fy, c);
        sure++;
    }
    /* With a corner behind the eye or far outside the console reports an error, and games then
       leave the surface out: a hole right in front of the camera. Here it can be drawn, so
       there was no error. */
    if (fine_deep && beyond && sure == n) {
        u32 f = regs->CP2C.r[31] & ~0x81C7E000u;        /* depth, place and direction cut off, division */
        if (f & 0x7F87E000) f |= 1u << 31;
        ((psxCP2Regs *) regs)->CP2C.r[31] = f;
    }
}

/* MFC2: one of them goes to a register, from there to the memory */
void
fine_fetch(u32 cop, u32 reg)
{
    if (!fine_on) return;
    if (cop == 15) cop = 14;
    s32 v = psxRegs.CP2D.r[cop];
    int i = cop - 12, ok = last[i].z != 0 && last[i].xy == v;
    fine_take(reg, (s16) v, v >> 16, last[i].x, last[i].y, ok ? last[i].z : 0);
}

/* SWC2: one of them goes to the memory */
void
fine_store(u32 addr, u32 reg)
{
    if (!fine_on) return;
    if (reg == 15) reg = 14;
    s32 v = psxRegs.CP2D.r[reg];
    int i = reg - 12, ok = last[i].z != 0 && last[i].xy == v;
    fine_corner(addr & 0x1FFFFFFF, (s16) v, v >> 16, last[i].x, last[i].y, ok ? last[i].z : 0);
}

/* LWC2, MTC2: one comes back, for instance to see which side of the polygon is in front;
   some games store it from there */
static void
back(u32 cop, u32 at, int reg, u32 v)
{
    float x, y, z;
    int   i = cop - 12;
    if (cop == 15) { last[0] = last[1]; last[1] = last[2]; i = 2; }
    last[i].z = 0;
    if (!fine_on || !fine_known(at, reg, &v, &x, &y, &z)) return;
    last[i].xy = v; last[i].x = x; last[i].y = y; last[i].z = z;
}
void fine_read(u32 addr, u32 cop)          { back(cop, addr, -1, 0); }
void fine_give(u32 cop, u32 value, u32 reg) { back(cop, 0, reg, value); }

/* Does the triangle show its front? The console takes the rounded and cut off corners for
   that. With one behind the eye the answer is often wrong: the game leaves the surface out,
   and a black hole flashes. With all three in space it can be said for sure. */
void
fine_nclip_after(psxCP2Regs *regs)
{
    double p[3][3];
    if (!fine_deep) return;
    for (int i = 0; i < 3; i++) {
        if (last[i].z == 0 || last[i].xy != (s32) regs->CP2D.r[12 + i]) return;
        double w = last[i].z > 0 ? last[i].z : last[i].z + FINE_SPACE;
        p[i][0] = last[i].z > 0 ? last[i].x * w : last[i].x;
        p[i][1] = last[i].z > 0 ? last[i].y * w : last[i].y;
        p[i][2] = w;
    }
    double d = p[0][0] * (p[1][1] * p[2][2] - p[2][1] * p[1][2]) + p[1][0] * (p[2][1] * p[0][2] - p[0][1] * p[2][2])
             + p[2][0] * (p[0][1] * p[1][2] - p[1][1] * p[0][2]);
    s32 now = (s32) regs->CP2D.r[24];
    if (d > 0 && now <= 0) now = now < 0 && now > -0x7fffffff ? -now : 1;
    else if (d < 0 && now >= 0) now = now > 0 ? -now : -1;
    regs->CP2D.r[24] = now;
}
void fine_nclip(psxCP2Regs *regs, u32 code)    { gteGetHandler(code)(regs, code);    fine_nclip_after(regs); }
void fine_nclip_nf(psxCP2Regs *regs, u32 code) { gteGetHandler_nf(code)(regs, code); fine_nclip_after(regs); }

/* the same for the interpreter, when it is done */
void fine_rtp_after(psxCP2Regs *regs, u32 code) { if (fine_on) exact(regs, code); }

void
fine_rtp(psxCP2Regs *regs, u32 code)
{
    if ((code & 0x8043F) == (1 << 19 | GTEOP_RTPS)) gteRTPS_sf1lm0_arm64(regs, code);
    else gteGetHandler(code)(regs, code);
    if (fine_on) exact(regs, code);
}

void
fine_rtp_nf(psxCP2Regs *regs, u32 code)
{
    if ((code & 0x8043F) == (1 << 19 | GTEOP_RTPS)) gteRTPS_sf1lm0_nf_arm64(regs, code);
    else gteGetHandler_nf(code)(regs, code);
    if (fine_on) exact(regs, code);
}
