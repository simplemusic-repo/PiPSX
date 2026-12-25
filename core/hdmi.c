/*
 * hdmi.c -- the picture rate of the monitor
 *
 * Only the rate changes, never the resolution: whatever the monitor did with the
 * form of the picture stays as it was. What the monitor says it can do is used in
 * this order: a TV mode, a timing of its own, a listed PC mode, any rate within
 * its limits. Many monitors can do more than they say: then the same modes as an
 * attempt, the question after the start (menu.c) makes that safe.
 */
#include "hdmi.h"
#include <stdio.h>
#include <string.h>

static int near_(int a, int b) { return a - b <= 1 && b - a <= 1; }

static int
aspect(int w, int h)
{
    static const struct { int w, h, code; } t[] = { { 4, 3, 1 }, { 5, 4, 4 }, { 16, 10, 5 }, { 16, 9, 3 } };
    int best = 3, least = 1 << 30;
    for (int i = 0; i < 4; i++) {
        int d = w * 1000 / h - t[i].w * 1000 / t[i].h;
        if (d < 0) d = -d;
        if (d < least) { least = d; best = t[i].code; }
    }
    return best;
}

/* one of the 18 byte descriptors as hdmi_timings; there 1 means a negative sync */
static int
own_timing(const unsigned char *d, int w, int h, int hz, char *out, unsigned size)
{
    int clock = (d[0] | d[1] << 8) * 10000;
    int ha = d[2] | (d[4] & 0xF0) << 4, hb = d[3] | (d[4] & 15) << 8, va = d[5] | (d[7] & 0xF0) << 4, vb = d[6] | (d[7] & 15) << 8;
    int hf = d[8] | (d[11] & 0xC0) << 2, hs = d[9] | (d[11] & 0x30) << 4;
    int vf = d[10] >> 4 | (d[11] & 12) << 2, vs = (d[10] & 15) | (d[11] & 3) << 4;
    int digital = (d[17] & 0x18) == 0x18;

    if (!clock || (d[17] & 0x80) || ha != w || va != h || hb <= hf + hs || vb <= vf + vs) return 0;
    if (!near_((int) ((clock + (ha + hb) * (va + vb) / 2) / ((ha + hb) * (va + vb))), hz)) return 0;
    snprintf(out, size, "%d %d %d %d %d %d %d %d %d %d 0 0 0 %d 0 %d %d", ha, digital ? !(d[17] & 2) : 0, hf, hs, hb - hf - hs,
             va, digital ? !(d[17] & 4) : 0, vf, vs, vb - vf - vs, hz, clock, aspect(w, h));
    return 1;
}

/* 70 Hz as VGA has them, a little more than 70.086, with short gaps as CVT has them */
static int
vga_timing(int w, int h, char *out, unsigned size)
{
    static const int sync[6] = { 5, 4, 5, 5, 7, 6 };        /* lines, by the form of the picture */
    int gap = 4, vs = sync[aspect(w, h)], clock;

    while ((long long) gap * 1000000 < 460ll * 70 * (h + gap)) gap++;       /* 460 us */
    if (gap < 3 + vs + 6) gap = 3 + vs + 6;
    clock = (int) (((long long) (w + 160) * (h + gap) * 701 / 10 + 9999) / 10000) * 10000;
    snprintf(out, size, "hdmi_timings%%s=%d 0 48 32 80 %d 1 3 %d %d 0 0 0 70 0 %d %d\n", w, h, vs, gap - 3 - vs, clock, aspect(w, h));
    return clock / 1000000 + 1;
}

int
hdmi_lines(const unsigned char *e, int blocks, int w, int h, int rate, char *out, unsigned size)
{
    static const int rates[RATE_COUNT] = { 0, 50, 60, 70, 75 };
    static const struct { int w, h, hz, mode; } pc[] = {
        { 640, 480, 60, 4 }, { 640, 480, 75, 6 }, { 800, 600, 60, 9 }, { 800, 600, 75, 11 }, { 1024, 768, 60, 16 },
        { 1024, 768, 75, 18 }, { 1152, 864, 75, 21 }, { 1280, 1024, 60, 35 }, { 1280, 1024, 75, 36 }
    };
    const unsigned char *x = blocks > 1 && e[128] == 2 ? e + 128 : NULL, *limits = NULL;
    int  most = 165;
    int  hz, group = 2, mode = 87, hdmi = 0, sound = 0, tv = 0, clock = 0, listed = 0, said = 1;
    char extra[160] = "", t[130];

    out[0] = 0;
    if (rate <= RATE_AUTO || rate >= RATE_COUNT || w < 320 || h < 200) return 0;
    hz = rates[rate];
    if (blocks < 1 || e[0] || e[1] != 255 || e[7]) { said = 0; goto attempt; }
    if (x) {
        sound = x[3] >> 6 & 1;
        for (int i = 4; i < x[2] && i < 127; i += 1 + (x[i] & 31)) {
            int n = x[i] & 31, tag = x[i] >> 5;
            if (i + n > 126) break;
            if (tag == 3 && n >= 3 && x[i + 1] == 3 && x[i + 2] == 12 && x[i + 3] == 0) hdmi = 1;
            for (int k = 1; tag == 2 && k <= n; k++) {
                int v = x[i + k] & 127;
                if ((w == 1920 && h == 1080 && ((v == 31 && hz == 50) || (v == 16 && hz == 60)))
                    || (w == 1280 && h == 720 && ((v == 19 && hz == 50) || (v == 4 && hz == 60)))) tv = v;
            }
        }
    }

    if (tv) { group = 1; mode = tv; goto found; }
    for (int i = 54; i <= 108; i += 18) {
        if (hz != 70 && own_timing(e + i, w, h, hz, t, sizeof t)) { snprintf(extra, sizeof extra, "hdmi_timings%%s=%s\n", t); goto found; }
        if (!e[i] && !e[i + 1] && e[i + 3] == 0xFD) limits = e + i;
    }
    if (hz != 70 && x && x[2] >= 4)
        for (int i = x[2]; i + 18 <= 127; i += 18)
            if (own_timing(x + i, w, h, hz, t, sizeof t)) { snprintf(extra, sizeof extra, "hdmi_timings%%s=%s\n", t); goto found; }

    if ((w == 640 && h == 480 && e[35] & (hz == 60 ? 0x20 : hz == 75 ? 0x04 : 0)) || (w == 800 && h == 600 && (hz == 60 ? e[35] & 1 : hz == 75 ? e[36] & 0x40 : 0))
        || (w == 1024 && h == 768 && e[36] & (hz == 60 ? 8 : hz == 75 ? 2 : 0)) || (w == 1280 && h == 1024 && hz == 75 && e[36] & 1)) listed = 1;
    for (int i = 38; i < 54; i += 2) {
        static const int num[4] = { 10, 3, 4, 9 }, den[4] = { 16, 4, 5, 16 };
        int sw = (e[i] + 31) * 8, a = e[i + 1] >> 6;
        if ((e[i] != 1 || e[i + 1] != 1) && sw == w && near_(sw * num[a] / den[a], h) && (e[i + 1] & 63) + 60 == hz) listed = 1;
    }
    if (listed)
        for (unsigned i = 0; i < sizeof pc / sizeof pc[0]; i++)
            if (pc[i].w == w && pc[i].h == h && pc[i].hz == hz) { mode = pc[i].mode; goto found; }

    /* CVT, with short gaps when the long ones need too much */
    {
        int line  = (h + h / 20) * hz / 1000, shortgap = 0;
        int vmin = 0, vmax = 0, hmax = 0;
        if (hdmi) most = 297;
        if (limits) {
            vmin = limits[5] + ((limits[4] & 3) == 3 ? 255 : 0);
            vmax = limits[6] + (limits[4] & 2 ? 255 : 0);
            hmax = limits[8] + (limits[4] & 8 ? 255 : 0);
            if (limits[9] && limits[9] * 10 < most) most = limits[9] * 10;
        }
        if (!listed && (!limits || hz < vmin || hz > vmax || line > hmax)) { said = 0; goto attempt; }
        clock = (int) ((long long) (w + w / 3) * (h + h / 20) * hz / 1000000);
        if (hz == 70) {
            clock = vga_timing(w, h, extra, sizeof extra);
            if (clock > most) { said = 0; goto attempt; }
            goto found;
        }
        if (clock > most) { shortgap = 1; clock = (int) ((long long) (w + 160) * (h + h / 25) * hz / 1000000); }
        if (clock > most) { said = 0; goto attempt; }
        snprintf(extra, sizeof extra, "hdmi_cvt%%s=%d %d %d %d 0 0 %d\n", w, h, hz, aspect(w, h), shortgap);
    }

    goto found;

attempt:
    group = 2;
    mode  = 87;
    clock = 0;
    if (hz == 70) {
        clock = vga_timing(w, h, extra, sizeof extra);
        if (clock > 297) return 0;
    }
    else if (w == 1920 && h == 1080 && hz != 75) { group = 1; mode = hz == 50 ? 31 : 16; }
    else if (w == 1280 && h == 720 && hz != 75) { group = 1; mode = hz == 50 ? 19 : 4; }
    else {
        for (unsigned i = 0; i < sizeof pc / sizeof pc[0]; i++)
            if (pc[i].w == w && pc[i].h == h && pc[i].hz == hz) mode = pc[i].mode;
        if (mode == 87) {
            int full = (int) ((long long) (w + w / 3) * (h + h / 20) * hz / 1000000), gap = full > 165;
            clock = gap ? (int) ((long long) (w + 160) * (h + h / 25) * hz / 1000000) : full;
            if (clock > 297) return 0;
            snprintf(extra, sizeof extra, "hdmi_cvt%%s=%d %d %d %d 0 0 %d\n", w, h, hz, aspect(w, h), gap);
        }
    }

found:
    /* both sockets of a Pi 4 / 400; a Pi 3 has one */
    for (int port = 0; port < 2; port++) {
        const char *p = port ? ":1" : "";
        size_t      n = strlen(out);
        n += snprintf(out + n, size - n, "hdmi_group%s=%d\nhdmi_mode%s=%d\n", p, group, p, mode);
        if (n < size) n += snprintf(out + n, size - n, extra, p);
        if (n < size && sound) snprintf(out + n, size - n, "hdmi_drive%s=2\n", p);
    }
    if (!said) { size_t n = strlen(out); snprintf(out + n, size - n, "hdmi_force_mode=1\nhdmi_force_mode:1=1\n"); }
    if (clock > 160) { size_t n = strlen(out); snprintf(out + n, size - n, "hdmi_pixel_freq_limit=300000000\n"); }
    return said ? 1 : 2;
}

int
hdmi_lowest(const unsigned char *e, int blocks, int *khz)
{
    *khz = 30;
    if (blocks < 1 || e[0] || e[1] != 255 || e[7]) return 50;
    for (int i = 54; i <= 108; i += 18)
        if (!e[i] && !e[i + 1] && e[i + 3] == 0xFD) {
            *khz = e[i + 7] + (e[i + 4] & 4 ? 255 : 0);
            return e[i + 5] + (e[i + 4] & 1 ? 255 : 0);
        }
    return 50;
}
