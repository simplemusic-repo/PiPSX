/* update.c -- from Pi4000 (bm_update.c): the update from the menu.
 *
 * What it asks GitHub for: the list of releases (what is new since this
 * version), and the newest one's "Update PiPSX vX.XX.zip" (scripts/make-image.sh).
 * Without WLAN: the same file, copied to the drive PIPSX by hand. Nothing
 * happens on its own, only when somebody opens System > Update in the menu.
 *
 * The Pi must start again whatever happens, so the order is:
 *   1. The package goes to the card (sys/update.zip). GitHub names its
 *      SHA-256: anything else is thrown away.
 *   2. The new files for the drive PIPSXBOOT are unpacked NEXT to the old
 *      ones, into the folder "update", and read back from the card. Files that
 *      are the same already are left alone.
 *   3. What belongs to PiPSX on the drive PIPSX (the firmware of the radio) is
 *      replaced one by one where it differs.
 *   4. update/files.txt is written: from now on the change is decided.
 *   5. File by file the old and the new one change their contents. That is one
 *      sector on the card for each (bfat_swap): before it the old file is
 *      there, after it the new one, never none or half of one.
 *   6. The folder, now with the old files, becomes "previous". From there the
 *      version before can be put back: from the menu, or by hand on a PC by
 *      copying its contents over the drive.
 * When the power goes during 5 the Pi starts with some new and some old files,
 * and the next start finishes the change (bm_upd_service, first round).
 *
 * update/files.txt and previous/files.txt, a line per file:
 *   from=0.15 to=0.16
 *   <CRC-32 wanted> <size wanted> <CRC-32 before> <size before> <name>
 * "before" is - - for a file that is new. config.txt, hdmi.txt and cmdline.txt
 * are never touched: they hold the user's settings.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net.h"
#include "fat.h"
#include "bootfat.h"
#include "crypto.h"
#include "https.h"
#include "update.h"
#include "inflate.h"
#ifndef BM_NET_HOST_TEST
#include "wlan.h"
#else
int bm_wlan_cfg_on(void);
#endif
#ifndef BM_VERSION
#define BM_VERSION "0.00"                       /* the Makefile says it */
#endif

void kprintf(const char *fmt, ...);
#define u_alloc(n) malloc(n)
#define u_free(p)  free(p)
void *bm_tls_calloc(size_t n, size_t s)
{
    void *p = malloc(n * s);
    if (p) memset(p, 0, n * s);
    return p;
}
void bm_tls_free(void *p) { if (p) free(p); }

extern uint32_t bm_wlan_ms(void);
extern uint64_t bm_smb_unix_now(void);          /* UTC from the internet, 0: not known (net.c) */
extern int bm_upd_online(void);                 /* the WLAN has an address (net.c) */
extern int bm_upd_drives_quiet(int first);      /* updkern.cpp */
extern void bm_upd_restart(void);
extern void bm_upd_say_restart(void);           /* "update finished - please restart" */
extern void bm_upd_show(void);                  /* the bar has moved in the middle of long work */

#ifndef BM_UPD_LIST_URL
#define BM_UPD_LIST_URL "https://api.github.com/repos/simplemusic-repo/PiPSX/releases?per_page=15"
#endif
#define LIST_MAX   (512u * 1024u)               /* the list of releases */
#define NOTES_MAX  (48u * 1024u)
#define ZIP_MAX    (64u * 1024u * 1024u)
#define PIECE      (64u * 1024u)
#define ZIP_PATH   "sys/update.zip"

static void copy(char *d, const char *s, size_t max);
static volatile int state, percent, failure, back, lost, ask;    /* ask: 1 check, 2 start, 3 back, 4 restart */
static char ver[12], prev[12];
static char url[512], sum_want[65];
static uint32_t zip_size;
static char *notes;                             /* lines, each ended by a 0; the last one empty */
static uint32_t notes_n;
static const char *volatile notes_shown;

int bm_upd_state(void)      { return state; }
int bm_upd_busy(void)       { return state >= BM_UPD_QUIET; }
int bm_upd_percent(void)    { return percent; }
int bm_upd_error(void)      { return failure; }
int bm_upd_going_back(void) { return back; }
int bm_upd_settings_lost(void) { return lost; }
const char *bm_upd_version(void)  { return ver; }
const char *bm_upd_previous(void) { return prev; }
void bm_upd_ask_check(void)   { if (!bm_upd_busy() && state != BM_UPD_CHECK) { ask = 1; state = BM_UPD_CHECK; } }
void bm_upd_ask_start(void)   { if (state == BM_UPD_NEW) { percent = 0; back = 0; ask = 2; state = BM_UPD_QUIET; } }
void bm_upd_ask_back(void)    { if (!bm_upd_busy() && state != BM_UPD_CHECK && prev[0]) { percent = 0; back = 1; copy(ver, prev, sizeof ver); ask = 3; state = BM_UPD_QUIET; } }
void bm_upd_ask_restart(void) { if (state == BM_UPD_DONE) ask = 4; }
const char *bm_upd_line(int i)
{
    const char *p = notes_shown;
    if (!p) return NULL;
    for (; *p; p += strlen(p) + 1) if (!i--) return p;
    return NULL;
}

static int local; static char local_path[300];   /* the package is a file somebody copied to the drive PIPSX */
static int step;                                /* within the state */
static uint32_t bar_all;                        /* bytes to look through, 0: the bar goes another way */
static void fail(int e)
{
    kprintf("[UPDATE] stopped: error %d (step %d)\n", e, step);
    bm_https_stop();
    failure = e; step = 0; bar_all = 0;
    back = 0;
    state = BM_UPD_FAILED;
}

/* ---- versions: "v1.94" -> 1094; 0 for anything with more to it (betas) --------- */

static int version_of(const char *s)
{
    int a = 0, b = 0, n = 0;
    if (*s == 'v' || *s == 'V') s++;
    while (*s >= '0' && *s <= '9' && n++ < 3) a = a * 10 + *s++ - '0';
    if (!n || *s++ != '.') return 0;
    for (n = 0; *s >= '0' && *s <= '9' && n < 3; n++) b = b * 10 + *s++ - '0';
    return !n || *s ? 0 : a * 1000 + b;
}
static void copy(char *d, const char *s, size_t max) { size_t i = 0; while (s[i] && i + 1 < max) { d[i] = s[i]; i++; } d[i] = 0; }

/* "Update PiPSX v0.15.zip", and as GitHub names it, with dots for the blanks. The version goes to v[16] */
static int package_of(const char *s, char *v)
{
    static const char a[] = "Update?PiPSX?v";
    size_t n = strlen(s), k = sizeof a - 1;
    if (n < k + 7 || n > k + 15 || strcmp(s + n - 4, ".zip")) return 0;
    for (size_t i = 0; i < k; i++) if (a[i] == '?' ? !strchr(" ._-", s[i]) : a[i] != s[i]) return 0;
    char t[16];
    memcpy(t, s + k, n - 4 - k); t[n - 4 - k] = 0;
    if (!version_of(t)) return 0;
    if (v) strcpy(v, t);
    return 1;
}

/* ---- the list of releases: JSON ------------------------------------------------- */

typedef struct { const char *p, *e; } js_t;
static void js_ws(js_t *j) { while (j->p < j->e && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) j->p++; }
static int js_is(js_t *j, char c) { js_ws(j); if (j->p < j->e && *j->p == c) { j->p++; return 1; } return 0; }

/* text for the screen, whose font has ASCII only */
static const char *plain(uint32_t c)
{
    static char one[2];
    switch (c) {
    case 0xe4: return "ae"; case 0xf6: return "oe"; case 0xfc: return "ue"; case 0xdf: return "ss";
    case 0xc4: return "Ae"; case 0xd6: return "Oe"; case 0xdc: return "Ue";
    case 0xa0: case 0x202f: case 0x2009: return " ";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2212: return "-";
    case 0x2018: case 0x2019: case 0xb4: return "'";
    case 0x201c: case 0x201d: case 0x201e: case 0xab: case 0xbb: return "\"";
    case 0x2022: return "*"; case 0x2026: return "..."; case 0x2192: return "->"; case 0x2190: return "<-";
    case 0xd7: return "x"; case 0xb0: return ""; case 0xb5: return "u"; case 0x20ac: return "EUR"; case 0xa7: return "par.";
    case 0xe9: case 0xe8: case 0xea: return "e"; case 0xe1: case 0xe0: case 0xe2: case 0xe5: return "a"; case 0x142: return "l";
    case 0xf3: case 0xf2: case 0xf4: return "o"; case 0xed: return "i"; case 0xfa: return "u"; case 0xf1: return "n"; case 0xe7: return "c";
    case '\n': return "\n"; case '\t': return " "; case '\r': return "";
    }
    if (c < 32 || c > 126) return c < 0x2000 ? "?" : "";         /* pictures: nothing */
    one[0] = (char)c;
    return one;
}
/* a string; into o (cut at max) when o is given. Its bytes stay as they are
   (addresses, names) or become `plain` text. -1: broken */
static int js_str(js_t *j, char *o, uint32_t max, int text)
{
    uint32_t n = 0;
    if (!js_is(j, '"')) return -1;
    while (j->p < j->e && *j->p != '"') {
        uint32_t c = (uint8_t)*j->p++;
        if (c == '\\') {
            if (j->p >= j->e) return -1;
            c = (uint8_t)*j->p++;
            if (c == 'n') c = '\n'; else if (c == 'r') c = '\r'; else if (c == 't') c = '\t'; else if (c == 'b' || c == 'f') c = ' ';
            else if (c == 'u') {
                if (j->e - j->p < 4) return -1;
                c = 0;
                for (int k = 0; k < 4; k++) {
                    int h = *j->p++;
                    h = h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1;
                    if (h < 0) return -1;
                    c = c << 4 | (uint32_t)h;
                }
                if (c >= 0xd800 && c < 0xe000) c = 0x10000;      /* half of a picture */
            }
        } else if (c >= 0xc0 && text) {                          /* UTF-8 */
            int k = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            c &= 0x3fu >> k;
            while (k-- && j->p < j->e && ((uint8_t)*j->p & 0xc0) == 0x80) c = c << 6 | ((uint32_t)*j->p++ & 0x3f);
        }
        if (!o) continue;
        if (text) { for (const char *s = plain(c); *s; s++) if (n + 1 < max) o[n++] = *s; }
        else if (n + 1 < max && c < 256) o[n++] = (char)c;
    }
    if (o && max) o[n] = 0;
    return js_is(j, '"') ? (int)n : -1;
}
/* over a whole value of any kind */
static int js_skip(js_t *j)
{
    int deep = 0;
    do {
        js_ws(j);
        if (j->p >= j->e) return -1;
        char c = *j->p;
        if (c == '"') { if (js_str(j, NULL, 0, 0) < 0) return -1; }
        else if (c == '{' || c == '[') { deep++; j->p++; continue; }
        else if (c == '}' || c == ']') { if (!deep--) return -1; j->p++; }
        else if (c == ',' || c == ':') { if (!deep) return -1; j->p++; continue; }
        else while (j->p < j->e && *j->p != ',' && *j->p != '}' && *j->p != ']' && *j->p != ' ' && *j->p != '\n') j->p++;
    } while (deep);
    return 0;
}

static void note(char kind, const char *s, uint32_t n)
{
    if (notes_n + n + 3 >= NOTES_MAX) return;
    notes[notes_n++] = kind;
    memcpy(notes + notes_n, s, n);
    notes_n += n;
    notes[notes_n++] = 0;
    notes[notes_n] = 0;
}
/* Markdown's signs out of a line, in place: * ` and the address of a link */
static uint32_t undress(char *s)
{
    char *o = s, *b = s;
    while (*s) {
        if (*s == '`' || *s == '*') { s++; continue; }
        if (*s == ']' && s[1] == '(') { while (*s && *s != ')') s++; if (*s) s++; continue; }
        if (*s == '[' && strchr(s, ']') && strchr(s, ']')[1] == '(') { s++; continue; }
        *o++ = *s++;
    }
    while (o > b && o[-1] == ' ') o--;
    *o = 0;
    return (uint32_t)(o - b);
}
/* A release's text: its points and the headings over them, from the beginning
   and under "New" and "Fixed" - nothing about downloads, thanks or how to update. */
static void notes_from(char *t, const char *tag)
{
    char *held = NULL;                           /* a heading, till a point follows it */
    int in = 1, any = 0;
    for (char *l = t, *nx; l; l = nx) {
        nx = strchr(l, '\n');
        if (nx) *nx++ = 0;
        while (*l == ' ') l++;
        if (l[0] == '#') {
            char *h = l;
            while (*h == '#' || *h == ' ') h++;
            if (l[1] == '#' && l[2] != '#') { in = !strncmp(h, "What's new", 10) || !strncmp(h, "New", 3) || !strncmp(h, "Fixed", 5); held = NULL; continue; }
            l = h;
        }
        if (!in || !*l) continue;
        if ((l[0] == '-' || l[0] == '*') && l[1] == ' ') {
            if (!any) { note('V', tag, (uint32_t)strlen(tag)); any = 1; }
            if (held) { uint32_t n = undress(held); note('H', held, n); held = NULL; }
            uint32_t n = undress(l + 2);
            note('-', l + 2, n);
        } else held = l;
    }
}

/* all of the list. Returns the new state, or 0: it makes no sense */
static int read_list(const char *d, uint32_t len, int here)
{
    js_t j = { d, d + len };
    int best = 0, best_has = 0;
    char *text = u_alloc(32768);
    if (!text) return -1;
    notes_shown = NULL; notes_n = 0; notes[0] = 0; ver[0] = 0; lost = 0;
    int ok = js_is(&j, '[');
    while (ok && !js_is(&j, ']')) {
        char tag[24] = "", key[32], u[512] = "", dg[80] = "";
        int skip = 0; uint32_t sz = 0;
        text[0] = 0;
        ok = js_is(&j, '{');
        while (ok && !js_is(&j, '}')) {
            if (js_str(&j, key, sizeof key, 0) < 0 || !js_is(&j, ':')) { ok = 0; break; }
            js_ws(&j);
            if (!strcmp(key, "tag_name")) ok = js_str(&j, tag, sizeof tag, 0) >= 0;
            else if (!strcmp(key, "body") && j.p < j.e && *j.p == '"') ok = js_str(&j, text, 32768, 1) >= 0;
            else if (!strcmp(key, "draft") || !strcmp(key, "prerelease")) { if (j.p < j.e && *j.p == 't') skip = 1; ok = !js_skip(&j); }
            else if (!strcmp(key, "assets")) {
                ok = js_is(&j, '[');
                while (ok && !js_is(&j, ']')) {
                    char an[96] = "", au[512] = "", ad[80] = ""; uint32_t as = 0;
                    ok = js_is(&j, '{');
                    while (ok && !js_is(&j, '}')) {
                        if (js_str(&j, key, sizeof key, 0) < 0 || !js_is(&j, ':')) { ok = 0; break; }
                        js_ws(&j);
                        int str = j.p < j.e && *j.p == '"';
                        if (!strcmp(key, "name") && str) ok = js_str(&j, an, sizeof an, 0) >= 0;
                        else if (!strcmp(key, "browser_download_url") && str) ok = js_str(&j, au, sizeof au, 0) >= 0;
                        else if (!strcmp(key, "digest") && str) ok = js_str(&j, ad, sizeof ad, 0) >= 0;
                        else {
                            if (!strcmp(key, "size")) for (const char *s = j.p; s < j.e && *s >= '0' && *s <= '9'; s++) as = as * 10 + (uint32_t)(*s - '0');
                            ok = !js_skip(&j);
                        }
                        js_is(&j, ',');
                    }
                    js_is(&j, ',');
                    size_t n = strlen(an);
                    (void)n;
                    if (package_of(an, NULL)) { copy(u, au, sizeof u); copy(dg, ad, sizeof dg); sz = as; }
                }
            } else ok = !js_skip(&j);
            js_is(&j, ',');
        }
        js_is(&j, ',');
        if (!ok) break;
        int v = version_of(tag);
        if (skip || v <= here) continue;
        if (strstr(text, "<!-- pipsx-update: settings=reset -->")) lost = 1;
        notes_from(text, tag);
        if (v > best) {
            best = v;
            copy(ver, tag + (tag[0] == 'v'), sizeof ver);
            best_has = u[0] && !strncmp(dg, "sha256:", 7) && strlen(dg) == 71 && sz > 1024 && sz < ZIP_MAX;
            if (best_has) { copy(url, u, sizeof url); copy(sum_want, dg + 7, sizeof sum_want); zip_size = sz; }
        }
    }
    u_free(text);
    if (!ok) return 0;
    notes_shown = notes;
    return !best ? BM_UPD_NONE : best_has ? BM_UPD_NEW : BM_UPD_FULL;
}

/* the drive PIPSX: fat.cpp wants "pipsx/..." */
static const char *on_pipsx(char *b, const char *p) { snprintf(b, 320, p[0] ? "pipsx/%s" : "pipsx", p); return b; }
static int dfat_find(const char *p, bm_file_t *f)    { char b[320]; return bm_fat_find(on_pipsx(b, p), f); }
static int dfat_delete(const char *p)                { char b[320]; return bm_fat_delete(on_pipsx(b, p)); }
static int dfat_create(const char *d, const char *n, int dir, bm_file_t *f) { char b[320]; return bm_fat_create(on_pipsx(b, d), n, dir, f); }

/* ---- a buffer in memory, or the package on the card, as it comes in ------------- */

static uint8_t *buf; static uint32_t buf_n, buf_max;
static int to_memory(void *c, const uint8_t *d, uint32_t n)
{
    (void)c;
    if (buf_n + n > buf_max) return 1;
    memcpy(buf + buf_n, d, n);
    buf_n += n;
    return 0;
}
static bm_file_t zf;                            /* sys/update.zip */
static uint32_t z_at, z_from;                   /* bytes in it; where this connection began */
static bm_sha256_t sha;
static int card_bad;
static int to_card(void *c, const uint8_t *d, uint32_t n)
{
    (void)c;
    while (n) {
        uint32_t k = PIECE - buf_n;
        if (k > n) k = n;
        memcpy(buf + buf_n, d, k);
        buf_n += k; d += k; n -= k;
        if (buf_n == PIECE) {
            if (z_at + buf_n > zip_size) return 1;
            if (bm_fat_write_at(&zf, z_at, buf, buf_n)) { card_bad = 1; return 1; }
            bm_sha256_update(&sha, buf, buf_n);
            z_at += buf_n; buf_n = 0;
        }
    }
    return 0;
}
static void drop_buf(void) { if (buf) { u_free(buf); buf = NULL; } buf_n = 0; }

static int net_error(int r)
{
    return r == BM_HTTPS_E_TLS ? BM_UPDE_TLS : r == BM_HTTPS_E_MEM ? BM_UPDE_MEM : r == BM_HTTPS_E_DATE ? BM_UPDE_CLOCK
         : r == BM_HTTPS_E_HTTP ? BM_UPDE_HTTP : r == BM_HTTPS_E_SINK ? BM_UPDE_BROKEN : BM_UPDE_NET;
}

/* ---- the package ----------------------------------------------------------------- */

typedef struct { uint32_t off, csize, size, crc; uint16_t method; uint8_t boot, take; uint16_t name; } ent_t;
static ent_t *ents; static int nents;
static char *names; static uint32_t names_n;    /* paths on their drive: "kernel8-rpi4.img", "sys/wlan/..." */
static uint32_t work_all, work_done;            /* bytes to unpack, for the bar */
static const char *name_of(const ent_t *e) { return names + e->name; }

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static void drop_zip(void) { if (ents) { u_free(ents); ents = NULL; } if (names) { u_free(names); names = NULL; } nents = 0; }

static int path_ok(const char *s)
{
    int n = 0, part = 0;
    for (; *s; s++, n++) {
        if (*s < 33 || *s > 126 || strchr("\\:*?\"<>|", *s)) return 0;
        if (*s == '/') { if (!part) return 0; part = 0; }
        else { if (!part && *s == '.') return 0; if (++part > 90) return 0; }
    }
    return part && n < 200;
}
static int same_word(const char *a, const char *b)
{
    for (; *a || *b; a++, b++) if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != (*b >= 'A' && *b <= 'Z' ? *b + 32 : *b)) return 0;
    return 1;
}

/* what an update may replace on the drive PIPSX */
static int ours(const char *p)
{
    static const char *const d[] = { "sys/bt/", "sys/wlan/" };
    for (int i = 0; i < 2; i++) if (!strncmp(p, d[i], strlen(d[i]))) return 1;
    return 0;
}

/* the package's table. 0, or the error */
static int open_zip(void)
{
    static const char dp[] = "PIPSX/";                                /* for that drive; all others are for PIPSXBOOT */
    uint8_t t[1024];
    uint32_t n = z_at < sizeof t ? z_at : (uint32_t)sizeof t, at = z_at - n;
    if (n < 22 || bm_fat_read_at(&zf, at, t, n) != (int)n) return BM_UPDE_BROKEN;
    int e = (int)n - 22;
    while (e >= 0 && memcmp(t + e, "PK\5\6", 4)) e--;
    if (e < 0) return BM_UPDE_BROKEN;
    uint32_t cnt = le16(t + e + 10), size = le32(t + e + 12), start = le32(t + e + 16);
    if (!cnt || cnt > 2000 || size > 512u * 1024u || start > z_at || size > z_at - start) return BM_UPDE_BROKEN;
    drop_zip();
    uint8_t *d = u_alloc(size);
    ents = u_alloc(cnt * sizeof *ents);
    names = u_alloc(size + cnt);
    int rc = !d || !ents || !names ? BM_UPDE_MEM : bm_fat_read_at(&zf, start, d, size) != (int)size ? BM_UPDE_CARD : 0;
    names_n = 0;
    uint32_t p = 0;
    for (uint32_t i = 0; !rc && i < cnt; i++) {
        if (size - p < 46 || memcmp(d + p, "PK\1\2", 4)) { rc = BM_UPDE_BROKEN; break; }
        const uint8_t *c = d + p;
        uint32_t nl = le16(c + 28), all = 46 + nl + le16(c + 30) + le16(c + 32);
        if (all > size - p) { rc = BM_UPDE_BROKEN; break; }
        p += all;
        char *nm = names + names_n;
        memcpy(nm, c + 46, nl); nm[nl] = 0;
        if (!nl || nm[nl - 1] == '/') continue;                       /* a folder */
        ent_t *x = &ents[nents];
        x->method = (uint16_t)le16(c + 10); x->crc = le32(c + 16); x->csize = le32(c + 20); x->size = le32(c + 24);
        x->off = le32(c + 42); x->take = 0;
        if ((le16(c + 8) & 1u) || (x->method != 0 && x->method != 8) || x->off > start || x->csize > start || x->size > ZIP_MAX) { rc = BM_UPDE_BROKEN; break; }
        uint32_t cut;
        if (!strncmp(nm, dp, sizeof dp - 1)) { x->boot = 0; cut = sizeof dp - 1; }
        else if (!strcmp(nm, "update.ini")) { x->boot = 2; cut = 0; }
        else if (!strcmp(nm, "UPDATE.txt")) continue;
        else { x->boot = 1; cut = 0; }
        if (!path_ok(nm + cut)) { rc = BM_UPDE_BROKEN; break; }
        if (x->boot == 0 && !ours(nm + cut)) continue;                /* never the user's files */
        if (x->boot == 1 && (same_word(nm + cut, "config.txt") || same_word(nm + cut, "hdmi.txt") || same_word(nm + cut, "cmdline.txt") ||
                             !strncmp(nm + cut, "update/", 7) || !strncmp(nm + cut, "previous/", 9))) continue;
        x->name = (uint16_t)(names_n + cut);
        if (names_n + nl > 0xfff0u) { rc = BM_UPDE_BROKEN; break; }
        names_n += nl + 1;
        nents++;
    }
    if (d) u_free(d);
    return rc;
}

/* unpack entry e: every piece goes to put(). Checks size and CRC-32. */
static tinfl_decompressor *infl; static uint8_t *dict, *in_b;
static struct { const ent_t *e; uint32_t in_at, in_left, in_n, in_p, out, crc; uint32_t dp; int over; } up;
static int unpack_begin(const ent_t *e)
{
    uint8_t h[30];
    if (bm_fat_read_at(&zf, e->off, h, 30) != 30 || memcmp(h, "PK\3\4", 4)) return BM_UPDE_BROKEN;
    if (!infl) infl = u_alloc(sizeof *infl);
    if (!dict) dict = u_alloc(TINFL_LZ_DICT_SIZE);
    if (!in_b) in_b = u_alloc(32768);
    if (!infl || !dict || !in_b) return BM_UPDE_MEM;
    memset(&up, 0, sizeof up);
    up.e = e;
    up.in_at = e->off + 30 + le16(h + 26) + le16(h + 28);
    up.in_left = e->csize;
    tinfl_init(infl);
    return 0;
}
static void unpack_end(void)
{
    if (infl) { u_free(infl); infl = NULL; }
    if (dict) { u_free(dict); dict = NULL; }
    if (in_b) { u_free(in_b); in_b = NULL; }
}
/* the next piece (up to 32 KB) in *d. Its length, 0: finished and right, <0: -error */
static int unpack_more(const uint8_t **d)
{
    for (;;) {
        if (up.in_p == up.in_n && up.in_left) {
            uint32_t n = up.in_left > 32768u ? 32768u : up.in_left;
            if (bm_fat_read_at(&zf, up.in_at, in_b, n) != (int)n) return -BM_UPDE_CARD;
            up.in_at += n; up.in_left -= n; up.in_n = n; up.in_p = 0;
        }
        uint32_t got;
        const uint8_t *o;
        if (up.e->method == 0) {
            got = up.in_n - up.in_p; o = in_b + up.in_p; up.in_p = up.in_n;
        } else {
            if (up.over) got = 0;
            else {
                size_t in = up.in_n - up.in_p, out = TINFL_LZ_DICT_SIZE - up.dp;
                tinfl_status s = tinfl_decompress(infl, in_b + up.in_p, &in, dict, dict + up.dp, &out, up.in_left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
                up.in_p += (uint32_t)in; got = (uint32_t)out;
                if (s < 0 || (s == TINFL_STATUS_NEEDS_MORE_INPUT && !up.in_left)) return -BM_UPDE_BROKEN;
                if (s == TINFL_STATUS_DONE) up.over = 1;
            }
            o = dict + up.dp;
            up.dp = (up.dp + got) & (TINFL_LZ_DICT_SIZE - 1);
        }
        if (got) {
            up.crc = (uint32_t)mz_crc32(up.crc, o, got);
            up.out += got;
            if (up.out > up.e->size) return -BM_UPDE_BROKEN;
            *d = o;
            return (int)got;
        }
        if (up.e->method == 8 ? !up.over && (up.in_p < up.in_n || up.in_left) : up.in_left != 0) continue;
        return up.out == up.e->size && up.crc == up.e->crc ? 0 : -BM_UPDE_BROKEN;
    }
}

/* ---- files on either drive ------------------------------------------------------- */

static int d_find(int boot, const char *p, bm_file_t *f) { return boot ? bfat_find(p, f) : dfat_find(p, f); }
static int d_read(int boot, const bm_file_t *f, uint32_t at, void *b, uint32_t n) { return boot ? bfat_read_at(f, at, b, n) : bm_fat_read_at(f, at, b, n); }
/* The bar while the files are looked through and change places: it goes from
   bar_from to 99 with every piece read from the card, so it never stands still. */
static uint32_t bar_done; static int bar_from;
#define LOOK_TO   8                             /* % of the bar: what differs? */
#define UNPACK_TO 60                            /* ... unpacking; the rest: looking through, changing places */
static void bar_begin(int from, uint32_t all) { bar_from = from; bar_done = 0; bar_all = all ? all : 1; percent = from; }
static void bar_more(uint32_t n)
{
    if (!bar_all) return;
    bar_done += n;
    int p = bar_from + (int)((uint64_t)bar_done * (uint32_t)(99 - bar_from) / bar_all);
    if (p > 99) p = 99;
    if (p > percent) { percent = p; bm_upd_show(); }
}
/* the CRC-32 of a file: 1 it is this one, 0 not, <0 cannot read */
static int crc_of(int boot, const char *path, uint32_t *crc, uint32_t *size)
{
    bm_file_t f;
    if (d_find(boot, path, &f) || f.is_dir || f.size > ZIP_MAX) return -1;
    uint32_t c = 0;
    for (uint32_t at = 0; at < f.size; ) {
        uint32_t n = (uint32_t)f.size - at > PIECE ? PIECE : (uint32_t)f.size - at;
        if (d_read(boot, &f, at, buf, n) != (int)n) return -2;
        c = (uint32_t)mz_crc32(c, buf, n);
        at += n;
        bar_more(n);
    }
    *crc = c; *size = (uint32_t)f.size;
    return 0;
}
static int is_this(int boot, const char *path, uint32_t crc, uint32_t size)
{
    bm_file_t f; uint32_t c, s;
    if (d_find(boot, path, &f) || f.size != size) return 0;
    return crc_of(boot, path, &c, &s) == 0 && c == crc && s == size;
}
/* "a/b/c.x": the folder, made with everything above it, and the name */
static int folder_for(int boot, const char *path, char *dir, uint32_t max, const char **name)
{
    const char *cut = NULL;
    bm_file_t f;
    for (const char *s = path; *s; s++) if (*s == '/') {
        char up_[200] = "";
        if ((uint32_t)(s - path) >= max || s - path >= 200) return -1;
        memcpy(dir, path, (size_t)(s - path)); dir[s - path] = 0;
        const char *nm = path;
        if (cut) { memcpy(up_, path, (size_t)(cut - path)); up_[cut - path] = 0; nm = cut + 1; }
        cut = s;
        if (!d_find(boot, dir, &f)) { if (!f.is_dir) return -1; continue; }
        char one[100];
        if (s - nm >= 100) return -1;
        memcpy(one, nm, (size_t)(s - nm)); one[s - nm] = 0;
        if (boot ? bfat_create(up_, one, 1, &f) : dfat_create(up_, one, 1, &f)) return -1;
    }
    if (!cut) dir[0] = 0;
    *name = cut ? cut + 1 : path;
    return 0;
}
static void join(char *o, const char *a, const char *b) { size_t n = strlen(a); memcpy(o, a, n); o[n] = '/'; strcpy(o + n + 1, b); }

/* A folder of PIPSXBOOT ("update" or "previous") goes, with everything in it.
   A file that shares its clusters with the one in use (the power went between
   the two halves of a swap) only loses its name: its clusters are the live ones. */
typedef struct { const char *dir; char name[96]; int is_dir, got; } one_t;
static int any_cb(const bm_file_t *f, void *v)
{
    one_t *o = v;
    if (f->name[0] == '.') return 0;
    memcpy(o->name, f->name, sizeof o->name);
    o->is_dir = f->is_dir; o->got = 1;
    return 1;
}
static int wipe(const char *dir, uint32_t root)     /* root: length of "update/" in dir's path */
{
    bm_file_t f;
    if (bfat_find(dir, &f)) return 0;
    if (!f.is_dir) return bfat_delete(dir);
    for (int k = 0; k < 2000; k++) {
        one_t o; char p[300];
        o.got = 0;
        bfat_list(dir, any_cb, &o);
        if (!o.got) return bfat_delete(dir);
        if (strlen(dir) + strlen(o.name) + 2 > sizeof p) return -1;
        join(p, dir, o.name);
        int r = o.is_dir ? wipe(p, root) : bfat_twins(p, p + root) ? bfat_forget(p) : bfat_delete(p);
        if (r) return r;
    }
    return -1;
}

/* ---- update/files.txt ------------------------------------------------------------ */

static char *list; static uint32_t list_n, list_max;    /* the text itself */
static void l_put(const char *s) { while (*s && list_n + 1 < list_max) list[list_n++] = *s++; list[list_n] = 0; }
static void l_num(uint32_t v) { char t[12]; int n = 11; t[n] = 0; do t[--n] = (char)('0' + v % 10); while (v /= 10); l_put(t + n); }
static void l_hex(uint32_t v) { char t[9]; t[8] = 0; for (int i = 7; i >= 0; i--, v >>= 4) t[i] = "0123456789abcdef"[v & 15]; l_put(t); }
static void drop_list(void) { if (list) { u_free(list); list = NULL; } list_n = 0; }
static int new_list(uint32_t max) { drop_list(); list = u_alloc(max); list_max = max; if (list) list[0] = 0; return list ? 0 : -1; }

typedef struct { uint32_t crc, size, ocrc, osize; int fresh; char name[200]; } item_t;
static uint32_t rd_num(const char **p, int base)
{
    uint32_t v = 0;
    for (;; (*p)++) {
        int c = **p, h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
        if (h >= base) return v;
        v = v * (uint32_t)base + (uint32_t)h;
    }
}
/* the next line; 1: there was one, -1: it is broken */
static int rd_item(const char **p, item_t *x)
{
    const char *s = *p;
    if (!strncmp(s, "end", 3)) return 0;
    x->crc = rd_num(&s, 16); if (*s++ != ' ') return -1;
    x->size = rd_num(&s, 10); if (*s++ != ' ') return -1;
    x->fresh = *s == '-';
    if (x->fresh) { if (strncmp(s, "- - ", 4)) return -1; s += 4; x->ocrc = x->osize = 0; }
    else { x->ocrc = rd_num(&s, 16); if (*s++ != ' ') return -1; x->osize = rd_num(&s, 10); if (*s++ != ' ') return -1; }
    int n = 0;
    while (*s && *s != '\r' && *s != '\n') { if (n > 198) return -1; x->name[n++] = *s++; }
    x->name[n] = 0;
    while (*s == '\r' || *s == '\n') s++;
    *p = s;
    return path_ok(x->name) ? 1 : -1;
}
/* reads <dir>/files.txt into list; checks that it is whole. 0 = ok, -1 it is
   not (the power went while it was written), -9 cannot tell. *p: its first item */
static int read_files(const char *dir, char *from, char *to, const char **p)
{
    char path[64]; bm_file_t f;
    join(path, dir, "files.txt");
    if (bfat_find(path, &f) || f.is_dir || f.size < 20 || f.size > 60000) return -1;
    if (new_list((uint32_t)f.size + 1) || bfat_read_at(&f, 0, list, (uint32_t)f.size) != (int)f.size) return -9;
    list_n = (uint32_t)f.size; list[list_n] = 0;
    const char *s = list;
    char *w[2] = { from, to };
    static const char *const k[2] = { "from=", " to=" };
    for (int i = 0; i < 2; i++) {
        size_t kl = strlen(k[i]); int n = 0;
        if (strncmp(s, k[i], kl)) return -1;
        s += kl;
        while (*s > ' ' && n < 11) w[i][n++] = *s++;
        w[i][n] = 0;
        if (!version_of(w[i])) return -1;
    }
    while (*s == '\r' || *s == '\n') s++;
    *p = s;
    item_t x; int r, n = 0;
    while ((r = rd_item(&s, &x)) == 1) n++;
    return r || !n ? -1 : 0;
}
static int write_boot(const char *dir, const char *name)
{
    char p[64]; bm_file_t f;
    join(p, dir, name);
    if (!bfat_find(p, &f) && bfat_delete(p)) return -1;
    if (bfat_create(dir, name, 0, &f) || bfat_write_at(&f, 0, list, list_n)) return -1;
    return 0;
}

/* ---- the change itself: from the folder "update", step by step --------------------- */

static void learn_previous(void)
{
    const char *p; char a[12], b[12];
    prev[0] = 0;
    if (!read_files("previous", a, b, &p)) copy(prev, b, sizeof prev);
    drop_list();
}

/* update/files.txt is there: bring every file into place. 0 = all of them are.
   Safe to run again from any point. */
static int do_switch(void)
{
    char from[12], to[12], p[220]; const char *s; item_t x; int r, whole = 1;
    if ((r = read_files("update", from, to, &s))) return r;
    copy(ver, to, sizeof ver);
    const char *first = s;
    while ((r = rd_item(&s, &x)) == 1) {                   /* is everything there? else do not begin */
        join(p, "update", x.name);
        if (is_this(1, x.name, x.crc, x.size) || is_this(1, p, x.crc, x.size)) continue;
        kprintf("[UPDATE] %s: neither old nor new?\n", x.name);
        return -2;
    }
    s = first;
    while ((r = rd_item(&s, &x)) == 1) {
        bm_file_t f;
        join(p, "update", x.name);
        if (bfat_twins(p, x.name)) {                       /* the power went in the middle of this one */
            if (bfat_forget(p)) return -3;
            if (!x.fresh) whole = 0;                       /* the old one is lost */
        }
        if (is_this(1, x.name, x.crc, x.size)) { if (!x.fresh && bfat_find(p, &f)) whole = 0; continue; }
        if (!bfat_find(x.name, &f)) r = bfat_swap(x.name, p);
        else {
            char dir[200]; const char *nm;
            r = folder_for(1, x.name, dir, sizeof dir, &nm) ? -1 : bfat_rename(p, dir, nm);
        }
        if (r) { kprintf("[UPDATE] %s: could not be put in place (%d)\n", x.name, r); return -4; }
        kprintf("[UPDATE] %s\n", x.name);
    }
    /* the folder keeps the old ones: how to go back from here */
    char *was = list; uint32_t was_n = list_n;
    list = NULL;
    if (!whole || new_list(was_n + 64)) { u_free(was); drop_list(); return wipe("update", 7) ? -5 : 0; }
    l_put("from="); l_put(to); l_put(" to="); l_put(from); l_put("\r\n");
    int n = 0;
    s = first;
    while (rd_item(&s, &x) == 1) if (!x.fresh) {
        l_hex(x.ocrc); l_put(" "); l_num(x.osize); l_put(" "); l_hex(x.crc); l_put(" "); l_num(x.size); l_put(" "); l_put(x.name); l_put("\r\n");
        n++;
    }
    l_put("end\r\n");
    u_free(was);
    r = !n || wipe("previous", 9) || write_boot("update", "back.txt") || bfat_delete("update/files.txt")
        || bfat_rename("update", "", "previous") || bfat_rename("previous/back.txt", "previous", "files.txt");
    drop_list();
    if (r) { kprintf("[UPDATE] the version before could not be kept\n"); wipe("update", 7); }
    return 0;
}

/* ---- the main loop ------------------------------------------------------------------------ */

static uint32_t t_from; static int tries, cur;
static bm_file_t of;                            /* the file being written */
static uint32_t of_at; static int of_one;      /* it lies on the card in one piece (bfat_reserve) */

/* the package is on the card and right: choose what is needed */
static int prepare(void)
{
#if RASPPI >= 5
    static const char *const must[] = { "kernel_2712.img" };
#elif RASPPI == 3 && !defined(BM_NET_HOST_TEST)
    static const char *const must[] = { "kernel8.img" };
#else
    static const char *const must[] = { "kernel8-rpi4.img" };
#endif
    int e = open_zip(), have = 0, ini = -1;
    if (e) return e;
    for (int i = 0; i < nents; i++) {
        if (ents[i].boot == 2) ini = i;
        for (int k = 0; k < 1; k++) if (ents[i].boot == 1 && ents[i].size > 65536u && !strcmp(name_of(&ents[i]), must[k])) have |= 1 << k;
    }
    if (have != 1 || ini < 0 || ents[ini].size > 1000) return BM_UPDE_BROKEN;
    {   /* update.ini: which version, and from which one on it may be used */
        char t[1001]; uint32_t n = 0; const uint8_t *d; int k;
        if ((e = unpack_begin(&ents[ini]))) return e;
        while ((k = unpack_more(&d)) > 0) { memcpy(t + n, d, (size_t)k); n += (uint32_t)k; }
        if (k < 0) return -k;
        t[n] = 0;
        char v[12] = "", f[12] = "";
        for (char *l = t; l; l = strchr(l, '\n'), l = l ? l + 1 : l) {
            char *o = !strncmp(l, "version=", 8) ? v : !strncmp(l, "from=", 5) ? f : NULL;
            const char *s = l + (o == v ? 8 : 5);
            int q = 0;
            if (o) { while (*s > ' ' && q < 11) o[q++] = *s++; o[q] = 0; }
            if (!strncmp(l, "settings=reset", 14) && !lost) { lost = 1; return -1; }   /* not said before: say it and ask again */
        }
        if (strcmp(v, ver)) return BM_UPDE_BROKEN;
        if (version_of(f) > version_of(BM_VERSION)) return -2;
    }
    if (bfat_mount(1)) return BM_UPDE_CARD;
    if (wipe("update", 7)) return BM_UPDE_CARD;
    uint64_t need_b = 0, need_d = 0, all, fr;
    work_all = work_done = 0;
    for (int i = 0; i < nents; i++) {
        ent_t *x = &ents[i];
        if (x->boot > 1) continue;
        if (percent != i * LOOK_TO / nents) { percent = i * LOOK_TO / nents; bm_upd_show(); }
        x->take = !is_this(x->boot, name_of(x), x->crc, x->size);
        if (!x->take) continue;
        work_all += x->size;
        if (x->boot) need_b += x->size + 4096u; else need_d += x->size + 131072u;
    }
    if (need_b && (bfat_space(&all, &fr) || fr < need_b + (1u << 20))) {          /* the oldest one makes room */
        if (wipe("previous", 9)) return BM_UPDE_CARD;
        prev[0] = 0;
        if (bfat_space(&all, &fr) || fr < need_b + (1u << 20)) return BM_UPDE_SPACE;
    }
    if (need_d && (bm_fat_space(&all, &fr) || fr < need_d + (4u << 20))) return BM_UPDE_SPACE;
    bm_file_t f;
    if (need_b && bfat_create("", "update", 1, &f)) return BM_UPDE_CARD;
    if (!work_all) work_all = 1;
    return 0;
}

/* a part of the unpacking; 1: all files are done, 0: more to do, <0 -error */
static int unpack_step(void)
{
    char p[240], dir[200]; const char *nm;
    if (cur >= nents) return 1;
    ent_t *x = &ents[cur];
    if (!x->take) { cur++; of_at = 0; return 0; }
    if (!of_at) {
        int e = unpack_begin(x);
        if (e) return -e;
        if (x->boot) {
            join(p, "update", name_of(x));
            if (folder_for(1, p, dir, sizeof dir, &nm) || bfat_create(dir, nm, 0, &of)) return -BM_UPDE_CARD;
            of_one = bfat_reserve(&of, x->size) == 0;
        } else {
            if (!dfat_find(name_of(x), &of) && dfat_delete(name_of(x))) return -BM_UPDE_CARD;
            if (folder_for(0, name_of(x), dir, sizeof dir, &nm) || dfat_create(dir, nm, 0, &of)) return -BM_UPDE_CARD;
        }
    }
    static const uint8_t *d; static uint32_t left;          /* unpacked, not in buf yet */
    uint32_t n = 0; int k = 1;
    if (!of_at) left = 0;
    while (n < PIECE) {                                     /* full pieces: the card is written in whole sectors */
        if (!left) { if ((k = unpack_more(&d)) <= 0) break; left = (uint32_t)k; }
        uint32_t m = PIECE - n < left ? PIECE - n : left;
        memcpy(buf + n, d, m);
        d += m; left -= m; n += m;
    }
    if (k < 0) return k;
    if (n && (x->boot ? (of_one ? bfat_fill(&of, of_at, buf, n) : bfat_write_at(&of, of_at, buf, n)) : bm_fat_write_at(&of, of_at, buf, n))) return -BM_UPDE_CARD;
    of_at += n; work_done += n;
    if (k) return 0;
    /* all of it: read it back from the card */
    if (x->boot) join(p, "update", name_of(x)); else copy(p, name_of(x), sizeof p);
    if (!is_this(x->boot, p, x->crc, x->size)) { kprintf("[UPDATE] %s: does not read back right\n", name_of(x)); return -BM_UPDE_CARD; }
    cur++; of_at = 0;
    return 0;
}

/* everything is unpacked: write down what has to change places */
static int decide(void)
{
    if (new_list(names_n + 64u * (uint32_t)nents + 64u)) return BM_UPDE_MEM;
    l_put("from=" BM_VERSION " to="); l_put(ver); l_put("\r\n");
    int n = 0;
    for (int i = 0; i < nents; i++) {
        const ent_t *x = &ents[i];
        uint32_t c, s;
        if (x->boot != 1 || !x->take) continue;
        l_hex(x->crc); l_put(" "); l_num(x->size); l_put(" ");
        int r = crc_of(1, name_of(x), &c, &s);
        if (r == -2) return BM_UPDE_CARD;
        if (r) l_put("- -"); else { l_hex(c); l_put(" "); l_num(s); }
        l_put(" "); l_put(name_of(x)); l_put("\r\n");
        n++;
    }
    l_put("end\r\n");
    if (!n) return -1;                                      /* nothing on that drive differs */
    return write_boot("update", "files.txt") ? BM_UPDE_CARD : 0;
}

static void all_done(void)
{
    learn_previous();
    drop_buf(); drop_zip(); unpack_end(); drop_list();
    bm_file_t f;
    if (!dfat_find(ZIP_PATH, &f)) dfat_delete(ZIP_PATH);
    kprintf("[UPDATE] v%s is in place - restart\n", ver);
    percent = 100; step = 0; bar_all = 0;
    state = BM_UPD_DONE;
}
static void stop(int e)
{
    drop_buf(); drop_zip(); unpack_end(); drop_list();
    bm_file_t f;
    if (!dfat_find(ZIP_PATH, &f)) dfat_delete(ZIP_PATH);
    if (e != BM_UPDE_HALF && !bfat_find("update/files.txt", &f)) bfat_delete("update/files.txt");
    fail(e);
}

/* "Update PiPSX v0.15.zip" on the drive PIPSX, the newest one that is newer than this version */
static int local_best;
static int local_cb(const bm_file_t *f, void *v)
{
    char t[16]; int w;
    (void)v;
    if (f->is_dir || f->size < 1024 || f->size > ZIP_MAX || !package_of(f->name, t)) return 0;
    w = version_of(t);
    if (w <= version_of(BM_VERSION) || w <= local_best) return 0;
    local_best = w;
    copy(ver, t, sizeof ver);
    copy(local_path, f->name, sizeof local_path);
    zip_size = (uint32_t)f->size;
    return 0;
}
static int find_local(void)
{
    char b[320];
    local_best = 0;
    bm_fat_list(on_pipsx(b, ""), local_cb, NULL);
    return local_best != 0;
}
/* no answer from GitHub: is there a file on the card? */
static void no_list(int e)
{
    if (!find_local()) { fail(e); return; }
    bm_https_stop();
    kprintf("[UPDATE] v%s is on the card: %s\n", ver, local_path);
    notes_shown = NULL; notes_n = 0;
    if (notes) { note('-', local_path, (uint32_t)strlen(local_path)); notes_shown = notes; }
    local = 1; step = 0; failure = 0;
    state = BM_UPD_NEW;
}

static void check_round(void)
{
    int r;
    switch (step) {
    case 0:
        failure = 0; lost = 0; back = 0; local = 0;
        t_from = bm_wlan_ms();
        step = 1;
        /* fall through */
    case 1:                                                 /* an address and the time */
        if (!notes) { notes = u_alloc(NOTES_MAX); if (notes) notes[0] = 0; }
        if (!bm_upd_online()) { if (!bm_wlan_cfg_on() || bm_wlan_ms() - t_from > 15000u) no_list(BM_UPDE_WLAN); return; }
        if (!bm_smb_unix_now()) { if (bm_wlan_ms() - t_from > 15000u) no_list(BM_UPDE_CLOCK); return; }
        drop_buf();
        buf = u_alloc(LIST_MAX); buf_max = LIST_MAX;
        if (!notes || !buf) { drop_buf(); no_list(BM_UPDE_MEM); return; }
        r = bm_https_start(BM_UPD_LIST_URL, 0, bm_smb_unix_now(), to_memory, NULL);
        if (r) { drop_buf(); no_list(net_error(r)); return; }
        step = 2;
        return;
    case 2:
        r = bm_https_step();
        if (r == BM_HTTPS_BUSY) return;
        if (r == BM_HTTPS_DONE) r = read_list((const char *)buf, buf_n, version_of(BM_VERSION)); else { drop_buf(); no_list(net_error(r)); return; }
        drop_buf();
        step = 0;
        if (r <= 0) { no_list(r ? BM_UPDE_MEM : BM_UPDE_HTTP); return; }
        kprintf("[UPDATE] this is v" BM_VERSION ", %s%s%s\n", r == BM_UPD_NONE ? "the newest" : "there is v", r == BM_UPD_NONE ? "" : ver,
                r == BM_UPD_FULL ? " (full image)" : "");
        state = r;
        return;
    }
}

static void load_round(void)
{
    int r;
    switch (step) {
    case 0: {
        drop_buf();
        buf = u_alloc(PIECE);
        if (!buf) { stop(BM_UPDE_MEM); return; }
        if (!dfat_find(ZIP_PATH, &zf) && dfat_delete(ZIP_PATH)) { stop(BM_UPDE_CARD); return; }
        if (dfat_create("sys", "update.zip", 0, &zf)) { stop(BM_UPDE_CARD); return; }
        z_at = 0; tries = 0; card_bad = 0;
        bm_sha256_init(&sha);
        step = 1;
    }   /* fall through */
    case 1:
        buf_n = 0;
        if (!bm_upd_online()) { if (bm_wlan_ms() - t_from > 30000u) stop(BM_UPDE_WLAN); return; }
        z_from = z_at;
        r = bm_https_start(url, z_at, bm_smb_unix_now(), to_card, NULL);
        if (r) { stop(net_error(r)); return; }
        step = 2;
        return;
    case 2:
        r = bm_https_step();
        if (z_from && bm_https_status() == 200 && !bm_https_resumed()) { bm_https_stop(); stop(BM_UPDE_HTTP); return; }
        {   int p = (int)((uint64_t)(z_at + buf_n) * 100u / zip_size);
            if (p > percent) percent = p > 100 ? 100 : p;       /* never back, also after a break */
        }
        if (r == BM_HTTPS_BUSY) return;
        if (r == BM_HTTPS_E_NET && ++tries < 6) {           /* the air: go on where it stopped */
            kprintf("[UPDATE] broken off at %u of %u bytes - again (%d)\n", z_at, zip_size, tries);
            t_from = bm_wlan_ms();
            step = 1;
            return;
        }
        if (r != BM_HTTPS_DONE) { stop(card_bad ? BM_UPDE_CARD : net_error(r)); return; }
        if (buf_n) {
            if (bm_fat_write_at(&zf, z_at, buf, buf_n)) { stop(BM_UPDE_CARD); return; }
            bm_sha256_update(&sha, buf, buf_n);
            z_at += buf_n; buf_n = 0;
        }
        {   uint8_t h[32]; int bad = z_at != zip_size;
            bm_sha256_final(&sha, h);
            for (int i = 0; i < 64; i++) {
                int c = "0123456789abcdef"[i & 1 ? h[i / 2] & 15 : h[i / 2] >> 4];
                if (c != (sum_want[i] >= 'A' && sum_want[i] <= 'F' ? sum_want[i] + 32 : sum_want[i])) bad = 1;
            }
            if (bad) { kprintf("[UPDATE] the package is not the one GitHub names\n"); stop(BM_UPDE_BROKEN); return; }
        }
        percent = 0; step = 0;
        state = BM_UPD_INSTALL;
        return;
    }
}

/* bytes that decide() and do_switch() read: the old file, and the new one in
   the folder; one of the same size in place is read there, too */
static uint32_t bar_need(void)
{
    uint32_t all = 0; bm_file_t f;
    for (int i = 0; i < nents; i++) {
        const ent_t *x = &ents[i];
        if (x->boot != 1 || !x->take) continue;
        all += x->size;
        if (!bfat_find(name_of(x), &f)) all += (uint32_t)f.size * (f.size == x->size ? 3u : 1u);
    }
    return all;
}
/* the same for the way back, from the list in the folder */
static uint32_t bar_need_back(void)
{
    char a[12], b[12]; const char *s; item_t x; bm_file_t f; uint32_t all = 0;
    if (!read_files("update", a, b, &s)) while (rd_item(&s, &x) == 1) {
        all += x.size;
        if (!bfat_find(x.name, &f) && f.size == x.size) all += 2u * x.size;
    }
    drop_list();
    return all;
}

static void install_round(void)
{
    int r;
    switch (step) {
    case 0:
        bm_upd_show();                                      /* now: the first look at the files takes a moment */
        if (back) { step = 3; return; }
        if (local) {                                        /* the copied file is the package; its sums are looked at while unpacking */
            drop_buf();
            buf = u_alloc(PIECE);
            if (!buf) { stop(BM_UPDE_MEM); return; }
            if (dfat_find(local_path, &zf) || zf.is_dir || zf.size != zip_size) { stop(BM_UPDE_CARD); return; }
            z_at = zip_size;
        }
        r = prepare();
        if (r == -1 || r == -2) {                           /* the package says something the list did not */
            stop(BM_UPDE_BROKEN);
            failure = 0;
            state = r == -1 ? BM_UPD_NEW : BM_UPD_FULL;
            return;
        }
        if (r) { stop(r); return; }
        cur = 0; of_at = 0;
        step = 1;
        return;
    case 1:
        r = unpack_step();
        percent = LOOK_TO + (int)((uint64_t)work_done * (UNPACK_TO - LOOK_TO) / work_all);
        if (r < 0) { stop(-r); return; }
        if (r) { bar_begin(UNPACK_TO, bar_need()); step = 2; }
        return;
    case 2:
        r = decide();
        if (r > 0) { stop(r); return; }
        if (r < 0) { wipe("update", 7); all_done(); return; }
        drop_list();
        step = 4;
        return;
    case 3:                                                 /* the version before: its folder says how */
        if (!buf) buf = u_alloc(PIECE);
        if (!buf) { stop(BM_UPDE_MEM); return; }
        if (bfat_mount(1) || wipe("update", 7) || bfat_rename("previous", "", "update")) { stop(BM_UPDE_CARD); return; }
        bar_begin(5, bar_need_back());
        step = 4;
        return;
    case 4:
        r = do_switch();
        if (r) { kprintf("[UPDATE] change not finished (%d)\n", r); stop(BM_UPDE_HALF); return; }
        all_done();
        return;
    }
}

void bm_upd_service(void)
{
    static int looked;
    if (!looked) {
        /* the first round with a card: which version can be put back, and is a
           change to be finished that the power interrupted? */
        if (bm_wlan_ms() < 8000u) return;
        looked = 1;
        if (bfat_mount(1)) return;
        bm_file_t f;
        /* two names for one thing: a rename was cut in the middle */
        if (bfat_twins("update", "previous")) bfat_forget(bfat_find("update/files.txt", &f) ? "update" : "previous");
        if (bfat_twins("previous/back.txt", "previous/files.txt")) bfat_forget("previous/back.txt");
        else if (!bfat_find("previous/back.txt", &f) && bfat_find("previous/files.txt", &f)) bfat_rename("previous/back.txt", "previous", "files.txt");
        if (!bfat_find("update/files.txt", &f)) {
            kprintf("[UPDATE] a change of version was interrupted - finishing it\n");
            buf = u_alloc(PIECE);
            int r = buf ? do_switch() : -9;
            drop_buf(); drop_list();
            if (r == -1) wipe("update", 7);                /* it was not decided yet: all is as before */
            else if (r) kprintf("[UPDATE] ... not possible (%d)\n", r);
            else if (strcmp(ver, BM_VERSION)) {
                kprintf("[UPDATE] v%s starts next time\n", ver);
                bm_upd_say_restart();
            }
        }
        else if (!bfat_find("update", &f)) wipe("update", 7);  /* one that did not get that far */
        if (!dfat_find(ZIP_PATH, &f)) dfat_delete(ZIP_PATH);
        learn_previous();
        return;
    }
    if (ask == 4) { ask = 0; bm_upd_restart(); return; }
    if (ask) { step = 0; if (ask > 1) bm_upd_drives_quiet(1); ask = 0; }
    switch (state) {
    case BM_UPD_CHECK:   check_round(); break;
    case BM_UPD_QUIET:   if (bm_upd_drives_quiet(0)) { step = 0; t_from = bm_wlan_ms(); state = back || local ? BM_UPD_INSTALL : BM_UPD_LOAD; } break;
    case BM_UPD_LOAD:    load_round(); break;
    case BM_UPD_INSTALL: install_round(); break;
    }
}
