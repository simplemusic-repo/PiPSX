/*
 * menu.c -- the menu: areas on the left, what belongs to them on the right.
 * Everything can be done with a controller: cross takes, circle goes back, L1/R1
 * change the area, text is written on a keyboard on the screen. It runs on core 0;
 * the console waits while the menu is open.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include "libretro.h"
#include "pipsx.h"
#include "menu.h"
#include "menufont.h"
#include "pad.h"
#include "../kernel/net/update.h"
#include "psx.h"
#include "../kernel/net/wlan.h"

#define T(de, en) (options.language ? (en) : (de))
#define W MENU_W
#define H MENU_H_

/* the keys of FN_: arrows, X C S D for cross circle square triangle, Q R for L1 R1, W E for L2 R2,
   L3 and R3 on F and G, Space select, Enter start */
#define KEYS_FIRST { 0x148, 0x150, 0x14B, 0x14D, 0x2D, 0x2E, 0x1F, 0x20, 0x10, 0x13, 0x11, 0x12, 0x21, 0x22, 0x39, 0x1C }
#ifdef PX_SLOW                                          /* Pi 3, Zero 2 W: the level "low" */
#define FIRST_RES 0
#define FIRST_TEXTURE 0
#else
#define FIRST_RES 1
#define FIRST_TEXTURE 1
#endif
static const px_options defaults = {
    .language = 1, .sound = SND_AUTO, .volume = 8, .shape = SHAPE_AUTO, .border = 0, .follow = 1, .bluetooth = 1,
    .res = FIRST_RES, .steady = 2, .texture = FIRST_TEXTURE, .colors = 1, .dither = 1, .smooth = 2, .reverb = 1, .bootlogo = 0,
    .mouse = 0, .mousespeed = 2, .keyboard = 1, .keys = KEYS_FIRST
};
px_options options = {
    .language = 1, .sound = SND_AUTO, .volume = 8, .shape = SHAPE_AUTO, .border = 0, .follow = 1, .bluetooth = 1,
    .res = FIRST_RES, .steady = 2, .texture = FIRST_TEXTURE, .colors = 1, .dither = 1, .smooth = 2, .reverb = 1, .bootlogo = 0,
    .mouse = 0, .mousespeed = 2, .keyboard = 1, .keys = KEYS_FIRST
};

/* ---------------- sys/pipsx.ini ---------------- */

static const struct { const char *name; int *v; int max; } ini[] = {
    { "language", &options.language, 1 }, { "showspeed", &options.speed, 1 }, { "output", &options.sound, SND_COUNT - 1 },
    { "volume", &options.volume, 10 }, { "shape", &options.shape, SHAPE_COUNT - 1 }, { "border", &options.border, 2 },
    { "follow", &options.follow, 1 }, { "bluetooth", &options.bluetooth, 1 }, { "gpiojoy", &options.gpiojoy, 2 },
    { "resolution", &options.res, 3 }, { "steady", &options.steady, 2 }, { "textures", &options.texture, 2 }, { "colors", &options.colors, 1 }, { "filter", &options.filter, FILTER_COUNT - 1 }, { "dither", &options.dither, 1 }, { "skip", &options.skip, 1 }, { "smooth", &options.smooth, 2 },
    { "reverb", &options.reverb, 1 }, { "bootlogo", &options.bootlogo, 1 }, { "hle", &options.hle, 1 }, { "sharedcard", &options.sharedcard, 1 }, { "slowcd", &options.slowcd, 1 }, { "clock", &options.clock, 2 },
    { "padtype1", &options.padtype[0], PADTYPE_COUNT - 1 }, { "padtype2", &options.padtype[1], PADTYPE_COUNT - 1 }, { "swap", &options.swap, 1 },
    { "mouse", &options.mouse, 2 }, { "mousespeed", &options.mousespeed, MOUSE_SPEEDS - 1 }, { "keyboard", &options.keyboard, 2 }
};
#define INI (int) (sizeof ini / sizeof *ini)

static char last_game[200];                             /* where the list stands after a start */

static char *root_path(const char *p, char *b, size_t n) { snprintf(b, n, "%s/%s", px_root(), p); return b; }

void
options_load(void)
{
    char  line[200], name[40], path[100];
    int   v, m = 0;
    FILE *f = fopen(root_path("sys/pipsx.ini", path, sizeof path), "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "pad = ", 6) && m < PAD_MAPS) {              /* pad = 16 numbers, the name */
            char *s = line + 6;
            for (int i = 0; i < PAD_FUNCTIONS; i++) {
                long b = strtol(s, &s, 10);
                options.map[m][i] = b >= 0 && b < PAD_BITS ? b : -1;
            }
            while (*s == ' ') s++;
            if (*s) snprintf(options.mapname[m++], sizeof options.mapname[0], "%.31s", s);
        } else if (!strncmp(line, "keys = ", 7)) {                      /* scan codes of FN_ */
            char *s = line + 7;
            for (int i = 0; i < PAD_FUNCTIONS; i++) { long k = strtol(s, &s, 10); options.keys[i] = k > 0 && k < 0x200 ? k : 0; }
        } else if (!strncmp(line, "last = ", 7)) snprintf(last_game, sizeof last_game, "%s", line + 7);
        else if (sscanf(line, "%39[a-z0-9] = %d", name, &v) == 2)
            for (int i = 0; i < INI; i++) if (!strcmp(name, ini[i].name) && v >= 0 && v <= ini[i].max) *ini[i].v = v;
    }
    fclose(f);
}

void
options_save(void)
{
    char  path[100];
    FILE *f = fopen(root_path("sys/pipsx.ini", path, sizeof path), "w");
    if (!f) return;
    for (int i = 0; i < INI; i++) fprintf(f, "%s = %d\n", ini[i].name, *ini[i].v);
    if (memcmp(options.keys, defaults.keys, sizeof options.keys)) {
        fprintf(f, "keys =");
        for (int i = 0; i < PAD_FUNCTIONS; i++) fprintf(f, " %d", options.keys[i]);
        fprintf(f, "\n");
    }
    if (last_game[0]) fprintf(f, "last = %s\n", last_game);
    for (int m = 0; m < PAD_MAPS; m++)
        if (options.mapname[m][0]) {
            fprintf(f, "pad =");
            for (int i = 0; i < PAD_FUNCTIONS; i++) fprintf(f, " %d", options.map[m][i]);
            fprintf(f, " %s\n", options.mapname[m]);
        }
    fclose(f);
}

/* for the log */
void
options_text(char *b, size_t size)
{
    size_t n = 0;
    b[0] = 0;
    for (int i = 0; i < INI && n < size; i++) n += snprintf(b + n, size - n, "%s%s %d", i ? ", " : "", ini[i].name, *ini[i].v);
}

/* all but the language and the controllers that have been set up */
void
options_defaults(void)
{
    px_options o = defaults;
    o.language = options.language;
    memcpy(o.mapname, options.mapname, sizeof o.mapname);
    memcpy(o.map, options.map, sizeof o.map);
    options = o;
}

/* the settings of the levels: resolution, steady, textures, colours */
#define LEVELS 4
static const signed char levels[LEVELS][4] = { { 0, 0, 0, 0 }, { 0, 2, 0, 1 }, { 1, 2, 1, 1 }, { 3, 2, 1, 1 } };
static int
level(void)
{
    for (int i = 0; i < LEVELS; i++)
        if (options.res == levels[i][0] && options.steady == levels[i][1] && options.texture == levels[i][2] && options.colors == levels[i][3]) return i;
    return -1;
}

/* ---------------- drawing ---------------- */

#define BACK1  0x23263A
#define BACK2  0x10121E
#define PANEL  0x2E3247
#define ROW    0x3A3F59
#define PICK   0xC9CBD6         /* the grey of the console */
#define DARK   0x1A1C28
#define TEXT   0xE8E9F0
#define DIM    0x9AA0B8
#define GREEN  0x45B98E
#define RED    0xE2606A
#define BLUE   0x7FA0E6
#define PINK   0xD98CC2
static const uint32_t symbol_color[4] = { BLUE, RED, PINK, GREEN };     /* cross, circle, square, triangle */

static uint32_t *px;

static inline uint32_t
mix(uint32_t a, uint32_t b, unsigned m)         /* m of 256 parts b */
{
    uint32_t rb = a & 0xFF00FF, g = a & 0x00FF00;
    rb += ((b & 0xFF00FF) - rb) * m >> 8;
    g  += ((b & 0x00FF00) - g) * m >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

/* rounded corners of radius r; m: how much covers, of 256 */
static void
box(int x, int y, int w, int h, int r, uint32_t c, unsigned m)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int cx = i < r ? r - i : i >= w - r ? i - (w - r - 1) : 0, cy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
            unsigned k = m;
            if (cx && cy) {
                int d = cx * cx + cy * cy, o = r * r;
                if (d > o + r) continue;
                if (d > o - r) k = m * (unsigned) (o + r - d) / (unsigned) (2 * r);
            }
            if (x + i < 0 || x + i >= W || y + j < 0 || y + j >= H) continue;
            uint32_t *p = &px[(y + j) * W + x + i];
            *p = k >= 256 ? c : mix(*p, c, k);
        }
}

/* one character of UTF-8 or a symbol */
static unsigned
next(const char **s)
{
    unsigned c = (unsigned char) *(*s)++;
    if ((c == 0xC2 || c == 0xC3) && (**s & 0xC0) == 0x80) return (c & 3) << 6 | (*(*s)++ & 0x3F);
    if (c >= 0x80) { while ((**s & 0xC0) == 0x80) (*s)++; return '?'; }
    return c;
}

static int
width(int face, const char *s)
{
    int n = 0;
    while (*s) n += px_faces[face].glyph[next(&s)].advance;
    return n;
}

static int
glyph(int face, int x, int y, unsigned ch, uint32_t c)
{
    const px_face  *f = &px_faces[face];
    const px_glyph *g = &f->glyph[ch & 255];
    const unsigned char *d = f->data + g->at;
    if (ch >= 1 && ch <= 4) c = symbol_color[ch - 1];
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++, d++) {
            int xx = x + g->x + i, yy = y + g->y + j;
            if (*d && xx >= 0 && xx < W && yy >= 0 && yy < H) px[yy * W + xx] = mix(px[yy * W + xx], c, *d + (*d >> 7));
        }
    return g->advance;
}

/* at most max wide, else it ends with "..."; returns where it ends */
static int
print(int face, int x, int y, const char *s, uint32_t c, int max)
{
    int dots = width(face, "..."), fits = max <= 0 || width(face, s) <= max, x0 = x;
    while (*s) {
        const char *t = s;
        unsigned ch = next(&t);
        if (!fits && x - x0 + px_faces[face].glyph[ch].advance + dots > max) {
            for (int i = 0; i < 3; i++) x += glyph(face, x, y, '.', c);
            break;
        }
        s = t;
        x += glyph(face, x, y, ch, c);
    }
    return x;
}
static void right(int face, int x, int y, const char *s, uint32_t c) { print(face, x - width(face, s), y, s, c, 0); }
static void middle(int face, int x, int y, const char *s, uint32_t c) { print(face, x - width(face, s) / 2, y, s, c, 0); }

/* the four symbols, large and faint; k: 0 cross, 1 circle, 2 square, 3 triangle */
static void
shape(uint32_t *p, int k, float cx, float cy, float r, uint32_t c, unsigned m)
{
    float w = r * 0.13f;
    for (int y = (int) (cy - r * 1.3f); y < cy + r * 1.3f; y++)
        for (int x = (int) (cx - r * 1.3f); x < cx + r * 1.3f; x++) {
            if (x < 0 || y < 0 || x >= W || y >= H) continue;
            float a = x - cx, b = y - cy, d;
            if (k == 0) {
                float u = fabsf(a + b) * 0.7071f, v = fabsf(a - b) * 0.7071f, lo = u < v ? u : v, hi = u < v ? v : u;
                d = hi > r ? hypotf(lo, hi - r) : lo;
            } else if (k == 1) d = fabsf(hypotf(a, b) - r * 0.95f);
            else if (k == 2) {
                float u = fabsf(a) - r * 0.82f, v = fabsf(b) - r * 0.82f;
                d = fabsf(u > 0 && v > 0 ? hypotf(u, v) : u > v ? u : v);
            } else {
                float u = fabsf(a) * 0.866f - (b + r) * 0.5f, v = b - r * 0.55f;        /* inside: both negative */
                d = fabsf(u > v ? u : v);
                if (b < -r * 1.1f) d = hypotf(a, b + r);
            }
            float q = (w - d) + 0.5f;
            if (q <= 0) continue;
            p[y * W + x] = mix(p[y * W + x], c, q >= 1 ? m : (unsigned) (m * q));
        }
}

static const uint32_t *
background(void)
{
    static uint32_t b[W * H];
    if (!b[W * H - 1]) {
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) b[y * W + x] = mix(BACK1, BACK2, (unsigned) ((y * 3 + x) * 255 / (H * 3 + W)));
        shape(b, 3, 806, 132, 84, GREEN, 26);
        shape(b, 1, 640, 292, 60, RED, 22);
        shape(b, 0, 858, 402, 92, BLUE, 26);
        shape(b, 2, 676, 556, 76, PINK, 22);
    }
    return b;
}

/* ---------------- what is on the screen ---------------- */

enum { MAIN, STATES, NETS, WRITE, ASSIGN, ASK, LIST, UPDATE };
static int screen[6], depth = -1;       /* screens on top of each other, -1: closed */
static int dirty;
static int area, inside, at, first;     /* inside: the cursor is on the right */
static char message[200];
static uint64_t message_until;

enum { A_GAME, A_GAMES, A_PICTURE, A_SOUND, A_PADS, A_CONSOLE, A_NET, A_SYSTEM, AREAS };

enum { R_NONE, R_RESUME, R_SAVE, R_LOAD, R_DISC, R_RESET, R_STOP,
       R_LEVEL, R_RES, R_STEADY, R_TEXTURE, R_COLORS, R_FILTER, R_DITHER, R_SKIP, R_FOLLOW, R_SHAPE, R_BORDER, R_SPEED,
       R_OUT, R_PLAYS, R_VOLUME, R_SMOOTH, R_REVERB, R_TONE,
       R_P1, R_TYPE1, R_P2, R_TYPE2, R_SWAP, R_ASSIGN, R_KEYS, R_KEYSET, R_MOUSE, R_MSPEED, R_GPIO, R_BT, R_BTSTATE, R_BTSCAN, R_BTPAIRED, R_BTDEV,
       R_BIOS = R_BTDEV + 6, R_HLE, R_LOGO, R_CARD, R_CDTIME, R_CLOCK,
       R_WLAN, R_NETNAME, R_NETSTATE, R_WEB, R_SHARE, R_SHAREPW,
       R_LANGUAGE, R_PI, R_VERSION, R_UPDATE, R_BEFORE, R_DEFAULTS, R_RESTART, R_OFF };
static int rows[32], nrows;
static int mouse_there;

static int  top(void)        { return depth < 0 ? -1 : screen[depth]; }
static void push(int s)      { if (depth < 5) screen[++depth] = s; dirty = 1; }
int         menu_is_open(void) { return depth >= 0; }

static void
say(const char *s)
{
    snprintf(message, sizeof message, "%s", s);
    message_until = px_micros() + 5000000;
    dirty = 1;
}

/* ---- games ---- */

typedef struct { char *path; char name[96]; } game_t;       /* path: below games/ */
#define GAMES 2000
static game_t *games;
static int     ngames, bios_files;

static int
ends(const char *s, const char *e)
{
    size_t n = strlen(s), m = strlen(e);
    return n > m && !strcasecmp(s + n - m, e);
}

static int by_name(const void *a, const void *b) { return strcasecmp(((const game_t *) a)->name, ((const game_t *) b)->name); }

/* names of the files of one folder; a .bin that has its .cue is not a game of its own,
   a folder is looked into, three deep */
static void
read_games(const char *below, int deep)
{
    static const char *const kinds[] = { ".cue", ".chd", ".pbp", ".iso", ".m3u", ".exe", ".ccd", ".mds", ".toc", ".cbn", ".img", ".bin" };
    char  path[400];
    DIR  *d;
    struct dirent *e;
    char **names = calloc(1000, sizeof *names);
    char  *dirs  = calloc(1000, 1);
    int    n = 0;

    snprintf(path, sizeof path, "%s/games%s%s", px_root(), below[0] ? "/" : "", below);
    if ((d = opendir(path))) {
        while (n < 1000 && (e = readdir(d)))
            if (e->d_name[0] != '.') { dirs[n] = e->d_type == DT_DIR; names[n++] = strdup(e->d_name); }
        closedir(d);
    }
    int lists = 0;
    for (int i = 0; i < n; i++) lists |= !dirs[i] && below[0] && ends(names[i], ".m3u");
    for (int i = 0; i < n; i++) {
        char full[400];
        snprintf(full, sizeof full, "%.200s%s%.190s", below, below[0] ? "/" : "", names[i]);
        if (dirs[i]) { if (deep) read_games(full, deep - 1); continue; }
        int kind = -1;
        for (int k = 0; k < (int) (sizeof kinds / sizeof *kinds); k++) if (ends(names[i], kinds[k])) kind = k;
        if (kind < 0 || ngames >= GAMES) continue;
        if (lists && !ends(names[i], ".m3u")) continue;     /* the discs of a list, in its own folder */
        if (kind >= 10) {                                   /* .img, .bin: only without a description */
            int has = 0;
            size_t m = strlen(names[i]) - 4;
            for (int k = 0; k < n; k++) {
                if (ends(names[k], ".cue") && (!strncasecmp(names[k], names[i], strlen(names[k]) - 4) || strstr(names[i], "(Track "))) has = 1;
                if (strlen(names[k]) == m + 4 && !strncasecmp(names[k], names[i], m) && (ends(names[k], ".ccd") || ends(names[k], ".mds") || ends(names[k], ".toc"))) has = 1;
            }
            if (has) continue;
        }
        game_t *g = &games[ngames++];
        g->path = strdup(full);
        snprintf(g->name, sizeof g->name, "%.95s", names[i]);
        char *dot = strrchr(g->name, '.');
        if (dot && dot != g->name) *dot = 0;
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    free(dirs);
}

static void
find_games(void)
{
    char path[100];
    DIR *d;
    struct dirent *e;
    if (!games) games = calloc(GAMES, sizeof *games);
    for (int i = 0; i < ngames; i++) free(games[i].path);
    ngames = 0;
    read_games("", 3);
    qsort(games, ngames, sizeof *games, by_name);
    bios_files = 0;
    if ((d = opendir(root_path("bios", path, sizeof path)))) {
        while ((e = readdir(d))) bios_files += e->d_type != DT_DIR && (ends(e->d_name, ".bin") || ends(e->d_name, ".rom"));
        closedir(d);
    }
}

/* ---- saved states ---- */

static int      slot, saving;
static uint16_t thumb[SLOTS][THUMB_W * THUMB_H];
static int      has[SLOTS];
static uint32_t when[SLOTS];
static void read_states(void) { for (int i = 0; i < SLOTS; i++) has[i] = state_thumb(i, thumb[i], &when[i]); }

/* ---- text ---- */

static char  text[65], text_title[80];
static int   text_for, key_x, key_y, key_set;               /* what it is for: R_NETNAME, R_SHAREPW */
static char  net_name[33];
static const char *const keys[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm,._" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM,._" },
    { "!\"#$%&'()*", "+/:;<=>?@[", "\\]^`{|}~ -", "1234567890" } };

static void
write_text(int what, const char *title_, const char *now)
{
    text_for = what;
    snprintf(text_title, sizeof text_title, "%s", title_);
    snprintf(text, sizeof text, "%s", now);
    key_x = key_y = key_set = 0;
    push(WRITE);
}

/* ---- the buttons of a controller ---- */

static int  as_slot = -1, as_fn;
static char as_name[32];
static signed char as_map[PAD_FUNCTIONS];
static int  as_keys[PAD_FUNCTIONS], as_key;      /* the same for the keyboard: scan codes; the one just pressed */
#define KEYBOARD (-2)                           /* as_slot */
static uint64_t as_until;
#define AS_SECONDS 8

/* ---- questions ---- */

static int ask_for, ask_yes;

/* ---------------- opening and closing ---------------- */

static uint32_t swallow;                /* buttons that are still down from the menu are not for the game */

static void
build(void)
{
    static const int game[]  = { R_RESUME, R_SAVE, R_LOAD, R_DISC, R_RESET, R_STOP, 0 };
    static const int pic[]   = { R_LEVEL, R_RES, R_STEADY, R_TEXTURE, R_COLORS, R_DITHER, R_FILTER, R_SKIP, R_FOLLOW, R_SHAPE, R_BORDER, R_SPEED, 0 };
    static const int snd[]   = { R_OUT, R_PLAYS, R_VOLUME, R_SMOOTH, R_REVERB, R_TONE, 0 };
    static const int pad[]   = { R_P1, R_TYPE1, R_P2, R_TYPE2, R_SWAP, R_ASSIGN, R_KEYS, R_KEYSET, R_MOUSE, R_MSPEED, R_GPIO, R_BT, R_BTSTATE, R_BTSCAN, 0 };
    static const int con[]   = { R_BIOS, R_HLE, R_LOGO, R_CARD, R_CDTIME, R_CLOCK, 0 };
    static const int net[]   = { R_WLAN, R_NETNAME, R_NETSTATE, R_WEB, R_SHARE, R_SHAREPW, 0 };
    static const int sys[]   = { R_LANGUAGE, R_PI, R_VERSION, R_UPDATE, R_BEFORE, R_DEFAULTS, R_RESTART, R_OFF, 0 };
    static const int *const all[AREAS] = { game, NULL, pic, snd, pad, con, net, sys };
    int was = at < nrows ? rows[at] : 0;

    nrows = 0;
    if (!all[area]) { if (at >= ngames) at = ngames ? ngames - 1 : 0; return; }
    for (const int *r = all[area]; *r; r++) {
        if (*r == R_DISC && psx_discs() < 2) continue;
        if (*r == R_DITHER && options.colors) continue;         /* there is nothing to hide then */
        if (*r == R_BEFORE && !bm_upd_previous()[0]) continue;
        if (*r == R_KEYSET && !options.keyboard) continue;
        if ((*r == R_MOUSE && !mouse_there) || (*r == R_MSPEED && (!mouse_there || !options.mouse))) continue;
        if ((*r == R_BTSTATE || *r == R_BTSCAN) && !options.bluetooth) continue;
        rows[nrows++] = *r;
    }
    if (area == A_PADS && options.bluetooth) {
        for (int i = 0; !bt_scanning() && i < bt_found() && i < 6; i++) rows[nrows++] = R_BTDEV + i;
        if (bt_paired()) rows[nrows++] = R_BTPAIRED;
    }
    for (int i = 0; i < nrows; i++) if (rows[i] == was) at = i;         /* the cursor stays on its row */
    if (at >= nrows) at = nrows ? nrows - 1 : 0;
}

static void
go_area(int a)
{
    do a = (a + AREAS) % AREAS; while (a == A_GAME && !psx_running() && a++ < AREAS);
    area  = a;
    at    = first = nrows = 0;
    if (a == A_GAMES) for (int i = 0; i < ngames; i++) if (!strcmp(games[i].path, last_game)) at = i;
    build();
    dirty = 1;
}

static void
open_menu(void)
{
    psx_pause(1);
    depth = -1;
    message[0] = 0;
    find_games();
    push(MAIN);
    go_area(psx_running() ? A_GAME : A_GAMES);
    inside = 1;
}

static void
close_menu(void)
{
    if (!psx_running()) return;
    depth = -1;
    options_save();
    psx_do(DO_OPTIONS, 0, NULL);
    psx_pause(0);
}

/* ---------------- labels and values ---------------- */

static const char *area_name(int a)
{
    static const char *const de[] = { "Spiel", "Spiele", "Bild", "Ton", "Controller", "Konsole", "Netzwerk", "System" };
    static const char *const en[] = { "Game", "Games", "Picture", "Sound", "Controllers", "Console", "Network", "System" };
    return T(de, en)[a];
}

static const char *
label(int r)
{
    if (r >= R_BTDEV && r < R_BTDEV + 6) return T("  gefunden", "  found");
    switch (r) {
        case R_RESUME:   return T("Weiterspielen", "Resume");
        case R_SAVE:     return T("Spielstand sichern", "Save state");
        case R_LOAD:     return T("Spielstand laden", "Load state");
        case R_DISC:     return T("CD wechseln", "Change disc");
        case R_RESET:    return T("Neu starten", "Reset");
        case R_STOP:     return T("Spiel beenden", "End game");
        case R_LEVEL:    return T("Verschönerung", "Improve the picture");
        case R_RES:      return T("  Auflösung", "  resolution");
        case R_STEADY:   return T("  Bild beruhigen", "  steady picture");
        case R_TEXTURE:  return T("  Texturen glätten", "  smooth textures");
        case R_COLORS:   return T("  Volle Farben", "  full colours");
        case R_FILTER:   return T("Filter", "Filter");
        case R_DITHER:   return T("  Farbraster der Konsole", "  console dithering");
        case R_SKIP:     return T("Bilder auslassen, wenn nötig", "Skip pictures if needed");
        case R_FOLLOW:   return T("Monitor folgt 50/60 Hz", "Monitor follows 50/60 Hz");
        case R_SHAPE:    return T("Form des Monitors", "Monitor shape");
        case R_BORDER:   return T("Rand", "Border");
        case R_SPEED:    return T("Tempo anzeigen", "Show speed");
        case R_OUT:      return T("Ausgang", "Output");
        case R_PLAYS:    return T("Zustand", "State");
        case R_VOLUME:   return T("Lautstärke", "Volume");
        case R_SMOOTH:   return T("Klangglättung", "Interpolation");
        case R_REVERB:   return T("Hall", "Reverb");
        case R_TONE:     return T("Testton", "Test tone");
        case R_P1:       return T("Spieler 1", "Player 1");
        case R_P2:       return T("Spieler 2", "Player 2");
        case R_TYPE1:
        case R_TYPE2:    return T("  erscheint als", "  works as");
        case R_SWAP:     return T("Spieler tauschen", "Swap players");
        case R_ASSIGN:   return T("Tasten zuweisen", "Assign buttons");
        case R_KEYS:     return T("Tastatur", "Keyboard");
        case R_KEYSET:   return T("  Tasten festlegen", "  set its keys");
        case R_MOUSE:    return T("PlayStation-Maus", "PlayStation mouse");
        case R_MSPEED:   return T("  Tempo", "  speed");
        case R_GPIO:     return T("Joysticks an GPIO", "Joysticks via GPIO");
        case R_BT:       return "Bluetooth";
        case R_BTSTATE:  return T("  Zustand", "  state");
        case R_BTSCAN:   return T("  Controller suchen", "  find controllers");
        case R_BTPAIRED: return T("  Gekoppelte vergessen", "  forget paired");
        case R_BIOS:     return T("BIOS-Dateien", "BIOS files");
        case R_CDTIME:   return T("Suchen auf der CD", "Searching on the disc");
        case R_CLOCK:    return T("Prozessor der Konsole", "Processor of the console");
        case R_HLE:      return T("Immer eingebautes BIOS", "Always built-in BIOS");
        case R_LOGO:     return T("Startbild der Konsole", "Console start-up picture");
        case R_CARD:     return T("Memory Card 1", "Memory card 1");
        case R_WLAN:     return "WLAN";
        case R_NETNAME:  return T("  Netz", "  network");
        case R_NETSTATE: return T("  Zustand", "  state");
        case R_WEB:      return T("  im Browser", "  in a browser");
        case R_SHARE:    return T("  Freigabe", "  share");
        case R_SHAREPW:  return T("  Kennwort dafür", "  its password");
        case R_LANGUAGE: return T("Sprache", "Language");
        case R_PI:       return "Raspberry Pi";
        case R_VERSION:  return "PiPSX";
        case R_UPDATE:   return T("Update suchen", "Look for an update");
        case R_BEFORE:   return T("  Vorige Version", "  version before");
        case R_DEFAULTS: return T("Auf Standard zurücksetzen", "Reset to defaults");
        case R_RESTART:  return T("Pi neu starten", "Restart the Pi");
        case R_OFF:      return T("Ausschalten", "Switch off");
        default:         return "";
    }
}

static const char *onoff(int v) { return v ? T("An", "On") : T("Aus", "Off"); }

static int  player_slot(int player);
static int  mouse_port(void);

static const char *
net_state(void)
{
    char ip[16];
    const char *e = bm_wlan_error();
    switch (bm_wlan_state()) {
        case BM_WLAN_OFF:       return T("aus", "off");
        case BM_WLAN_STARTING:  return T("startet ...", "starting ...");
        case BM_WLAN_READY:     return e[0] ? e : bm_wlan_scanning() ? T("sucht ...", "searching ...") : T("nicht verbunden", "not connected");
        case BM_WLAN_JOINING:   return T("verbindet ...", "connecting ...");
        case BM_WLAN_CONNECTED: return bm_net_ip(ip) ? T("verbunden", "connected") : T("holt Adresse ...", "getting an address ...");
        default:                return e[0] ? e : T("Fehler", "error");
    }
}

/* change: 1: cross changes it, at once or with a list */
static const char *
value(int r, int *change)
{
    static char b[100];
    char ip[16];
    *change = 0;
    if (r >= R_BTDEV && r < R_BTDEV + 6) return bt_found_name(r - R_BTDEV);
#define CH *change = 1; return
    switch (r) {
        case R_DISC:     snprintf(b, sizeof b, T("CD %d von %d", "disc %d of %d"), psx_disc() + 1, psx_discs()); CH b;
        case R_LEVEL:    CH level() < 0 ? T("Eigene", "Custom") : level() == 0 ? T("Aus", "Off") : level() == 1 ? T("Minimal", "Low") : level() == 2 ? T("Mittel", "Medium") : T("Hoch", "High");
        case R_RES:      CH options.res == 0 ? T("wie die Konsole", "as the console") : options.res == 1 ? T("doppelt", "2 x") : options.res == 2 ? T("dreifach", "3 x") : T("vierfach", "4 x");
        case R_STEADY:   CH options.steady == 0 ? onoff(0) : options.steady == 1 ? T("nur Zittern", "corners") : T("Zittern und Texturen", "corners and textures");
        case R_TEXTURE:  CH options.texture == 0 ? onoff(0) : options.texture == 1 ? T("3D-Objekte", "3D objects") : T("alle", "all");
        case R_COLORS:   CH onoff(options.colors);
        case R_FILTER:   CH options.filter == FILTER_SHARP ? T("Scharf", "Sharp") : options.filter == FILTER_SOFT ? T("Weich", "Soft") : T("Röhre", "Tube");
        case R_DITHER:   CH onoff(options.dither);
        case R_SKIP:     CH onoff(options.skip);
        case R_FOLLOW:   CH onoff(options.follow);
        case R_SHAPE: {
            static const char *const n[] = { "Auto", "4:3", "5:4", "16:10", "16:9" };
            CH n[options.shape];
        }
        case R_BORDER: {
            static const char *const de[] = { "Aus", "Schmal", "Breit" }, *const en[] = { "Off", "Narrow", "Wide" };
            CH T(de, en)[options.border];
        }
        case R_SPEED:    CH onoff(options.speed);
        case R_OUT: {
            static const char *const n[] = { "Auto", "HDMI", "USB" };
            CH options.sound < SND_JACK ? n[options.sound] : options.sound == SND_JACK ? T("Klinke", "Headphones") : T("Aus", "Off");
        }
        case R_PLAYS:    return menu_sound();
        case R_VOLUME:   snprintf(b, sizeof b, "%d", options.volume); CH b;
        case R_SMOOTH: {
            static const char *const de[] = { "Aus", "Einfach", "Wie die Konsole" }, *const en[] = { "Off", "Simple", "Like the console" };
            CH T(de, en)[options.smooth];
        }
        case R_REVERB:   CH onoff(options.reverb);
        case R_P1:
        case R_P2: {
            int pl = r == R_P2, m = mouse_port(), who = m == 0 ? pl - 1 : pl, s = who < 0 ? -1 : player_slot(who), k = who >= 0 && options.keyboard == who + 1;
            if (m == pl) return T("Maus", "mouse");
            if (s < 0) return k ? T("nur Tastatur", "keyboard only") : T("keiner", "none");
            snprintf(b, sizeof b, "%s%s", pads[s].name[0] ? pads[s].name : "?", k ? T(" + Tastatur", " + keyboard") : "");
            return b;
        }
        case R_TYPE1:
        case R_TYPE2:    CH options.padtype[r == R_TYPE2] == PADTYPE_DIGITAL ? T("Digital", "Digital") : "DualShock";
        case R_SWAP:     CH onoff(options.swap);
        case R_KEYS:     CH options.keyboard == 0 ? T("spielt nicht mit", "does not play") : options.keyboard == 1 ? T("Spieler 1", "player 1") : T("Spieler 2", "player 2");
        case R_MOUSE:    CH options.mouse == 0 ? T("Aus, nur im Menü", "Off, only in the menu") : options.mouse == 1 ? T("Anschluss 1", "port 1") : T("Anschluss 2, wenn frei", "port 2, if free");
        case R_MSPEED: {
            static const char *const de[MOUSE_SPEEDS] = { "sehr langsam", "langsam", "normal", "schnell", "sehr schnell" }, *const en[MOUSE_SPEEDS] = { "very slow", "slow", "normal", "fast", "very fast" };
            CH T(de, en)[options.mousespeed];
        }
        case R_GPIO:     CH options.gpiojoy == 0 ? T("Aus", "Off") : options.gpiojoy == 1 ? T("einer", "one") : T("zwei", "two");
        case R_BT:       CH onoff(options.bluetooth);
        case R_BTSTATE:  bt_status(b, options.language); return b;
        case R_BTSCAN:
            if (!bt_scanning()) return "";
            snprintf(b, sizeof b, T("noch %d s", "%d s left"), bt_scan_left());
            return b;
        case R_BTPAIRED: snprintf(b, sizeof b, "%d", bt_paired()); return b;
        case R_BIOS:
            if (!bios_files) return T("keine, eingebautes läuft", "none, built-in runs");
            snprintf(b, sizeof b, "%d", bios_files);
            return b;
        case R_CDTIME:   CH options.slowcd ? T("wie die Konsole", "as the console") : T("schnell", "fast");
        case R_CLOCK:    CH options.clock == 0 ? T("wie im Original", "as it was") : options.clock == 1 ? T("schneller", "faster") : T("viel schneller", "much faster");
        case R_HLE:      CH onoff(options.hle);
        case R_LOGO:     CH onoff(options.bootlogo);
        case R_CARD:     CH options.sharedcard ? T("eine für alle Spiele", "one for all games") : T("eine pro Spiel", "one for each game");
        case R_WLAN:     CH onoff(bm_wlan_cfg_on());
        case R_NETNAME: {
            char pw[65];
            snprintf(b, sizeof b, "%s", bm_wlan_ssid());
            return b[0] || bm_wlan_cfg_saved(b, pw) ? b : T("wählen ...", "choose ...");
        }
        case R_NETSTATE: return net_state();
        case R_WEB:      if (!bm_net_ip(ip)) return "-"; snprintf(b, sizeof b, "http://%s", ip); return b;
        case R_SHARE:    return "\\\\PIPSX\\pipsx";
        case R_SHAREPW:  return bm_net_smb_password();
        case R_LANGUAGE: CH options.language ? "English" : "Deutsch";
        case R_PI:       menu_info(b, sizeof b); return b;
        case R_VERSION:  return "v" PX_VERSION;
        case R_UPDATE: {
            int st = bm_upd_state();
            if (st == BM_UPD_NEW || st == BM_UPD_FULL) { snprintf(b, sizeof b, T("v%s ist da", "v%s is there"), bm_upd_version()); return b; }
            return st == BM_UPD_NONE ? T("neueste Version", "newest version") : bm_wlan_cfg_on() ? "" : T("braucht WLAN", "needs WLAN");
        }
        case R_BEFORE:   snprintf(b, sizeof b, "v%s", bm_upd_previous()); return b;
        default:         return "";
    }
#undef CH
}

/* ---------------- what a row does ---------------- */

static int wrap(int v, int n) { return n < 1 ? 0 : (v % n + n) % n; }

static void
states(int save)
{
    saving = save;
    read_states();
    push(STATES);
}

static void
ask(int what)
{
    ask_for = what;
    ask_yes = 0;
    push(ASK);
}

static int upd_top;                     /* the update: first row of its text that is shown */
#define UPD_ROWS 18

static void
start_assign(int s)
{
    as_slot = s;
    as_fn   = 0;
    snprintf(as_name, sizeof as_name, "%s", s == KEYBOARD ? T("Tastatur", "Keyboard") : pads[s].name);
    memset(as_keys, 0, sizeof as_keys);
    as_key  = 0;
    memset(as_map, -1, sizeof as_map);
    as_until = 0;
    push(ASSIGN);
}

static void
run_game(int i)
{
    char path[500];
    if (i < 0 || i >= ngames) return;
    snprintf(path, sizeof path, "%s/games/%s", px_root(), games[i].path);
    snprintf(last_game, sizeof last_game, "%s", games[i].path);
    options_save();
    psx_do(DO_START, 0, path);
    dirty = 1;
}

/* ---- rows with a choice: cross opens a list of what there is ---- */

static int list_row, list_n, list_at;

/* where a choice is kept, and how many there are; what is only on or off is not here */
static int *
choice(int r, int *n)
{
    switch (r) {
        case R_RES:      *n = 4; return &options.res;
        case R_STEADY:   *n = 3; return &options.steady;
        case R_TEXTURE:  *n = 3; return &options.texture;
        case R_FILTER:   *n = FILTER_COUNT; return &options.filter;
        case R_SHAPE:    *n = SHAPE_COUNT; return &options.shape;
        case R_BORDER:   *n = 3; return &options.border;
        case R_OUT:      *n = SND_COUNT; return &options.sound;
        case R_VOLUME:   *n = 11; return &options.volume;
        case R_SMOOTH:   *n = 3; return &options.smooth;
        case R_TYPE1:    *n = PADTYPE_COUNT; return &options.padtype[0];
        case R_TYPE2:    *n = PADTYPE_COUNT; return &options.padtype[1];
        case R_KEYS:     *n = 3; return &options.keyboard;
        case R_MOUSE:    *n = 3; return &options.mouse;
        case R_MSPEED:   *n = MOUSE_SPEEDS; return &options.mousespeed;
        case R_GPIO:     *n = 3; return &options.gpiojoy;
        case R_CDTIME:   *n = 2; return &options.slowcd;
        case R_CLOCK:    *n = 3; return &options.clock;
        case R_CARD:     *n = 2; return &options.sharedcard;
        case R_LANGUAGE: *n = 2; return &options.language;
        default:         *n = 0; return NULL;
    }
}

static void
choose(int r, int i)
{
    int n, *v = choice(r, &n);
    if (r == R_LEVEL) { options.res = levels[i][0]; options.steady = levels[i][1]; options.texture = levels[i][2]; options.colors = levels[i][3]; }
    else if (v) *v = i;
}

/* what is said in the list for i */
static void
choice_text(int r, int i, char *b, size_t size)
{
    int change;
    if (r == R_DISC) { snprintf(b, size, "CD %d", i + 1); return; }
    px_options keep = options;
    choose(r, i);
    snprintf(b, size, "%s", value(r, &change));
    options = keep;
}

static int
open_list(int r)
{
    int n, *v = choice(r, &n);
    if (r == R_LEVEL) { n = LEVELS; list_at = level() < 0 ? 2 : level(); }
    else if (r == R_DISC) { n = psx_discs(); list_at = psx_disc(); }
    else if (v) list_at = *v;
    if (n < 2) return 0;
    if (list_at < 0 || list_at >= n) list_at = 0;
    list_row = r;
    list_n   = n;
    push(LIST);
    return 1;
}

static void
listed(void)
{
    depth--;
    if (list_row == R_DISC) { if (list_at != psx_disc()) psx_do(DO_DISC, list_at, NULL); return; }
    int was = options.sharedcard;
    choose(list_row, list_at);
    build();
    if (was != options.sharedcard && psx_running()) say(T("Gilt ab dem nächsten Start des Spiels.", "Takes effect when the game is started again."));
    if (list_row == R_MOUSE && options.mouse == 1) say(T("Nur für Spiele mit Maus: Der Controller ist jetzt Spieler 2.", "For games with a mouse only: the controller is player 2 now."));
    if (list_row == R_GPIO && options.gpiojoy) say(T("Belegung wie bei BMC64: 1: BCM 17 18 27 22 23, 2: BCM 5 6 12 13 19", "Wired as for BMC64: 1: BCM 17 18 27 22 23, 2: BCM 5 6 12 13 19"));
}

/* cross on a row */
static void
act(int r)
{
    dirty = 1;
    if (r >= R_BTDEV && r < R_BTDEV + 6) { bt_pair(r - R_BTDEV); return; }
    if (open_list(r)) return;
    switch (r) {
        case R_COLORS:   options.colors ^= 1; build(); return;
        case R_DITHER:   options.dither ^= 1; return;
        case R_SKIP:     options.skip ^= 1; return;
        case R_FOLLOW:   options.follow ^= 1; return;
        case R_SPEED:    options.speed ^= 1; return;
        case R_REVERB:   options.reverb ^= 1; return;
        case R_SWAP:     options.swap ^= 1; return;
        case R_BT:       options.bluetooth ^= 1; build(); return;
        case R_HLE:      options.hle ^= 1; if (psx_running()) say(T("Gilt ab dem nächsten Start des Spiels.", "Takes effect when the game is started again.")); return;
        case R_LOGO:     options.bootlogo ^= 1; if (!bios_files) say(T("Das Startbild gibt es nur mit einer BIOS-Datei im Ordner bios.", "This needs a BIOS file in the folder bios.")); return;
        case R_WLAN:     bm_wlan_cfg_set_on(!bm_wlan_cfg_on()); return;
        case R_RESUME:   close_menu(); return;
        case R_SAVE:     states(1); return;
        case R_LOAD:     states(0); return;
        case R_RESET: case R_STOP: case R_DEFAULTS: case R_OFF: case R_RESTART: case R_BTPAIRED: case R_BEFORE: ask(r); return;
        case R_TONE:     menu_action(ACT_TONE); return;
        case R_BTSCAN:   if (bt_ready()) bt_scan(); return;
        case R_ASSIGN: {
            int p = player_slot(0);
            if (p < 0) say(T("Bitte zuerst einen Controller anschließen.", "Please connect a controller first."));
            else start_assign(p);
            return;
        }
        case R_KEYSET:   start_assign(KEYBOARD); return;
        case R_NETNAME:
            if (!bm_wlan_cfg_on()) bm_wlan_cfg_set_on(1);
            else bm_wlan_request_scan();
            slot = 0;
            push(NETS);
            return;
        case R_UPDATE:
            upd_top = 0;
            if (bm_upd_state() != BM_UPD_NEW && bm_upd_state() != BM_UPD_FULL) bm_upd_ask_check();
            push(UPDATE);
            return;
        case R_SHAREPW:  write_text(R_SHAREPW, T("Kennwort der Freigabe", "Password of the share"), bm_net_smb_password()); return;
    }
}

static void
answered(void)
{
    depth--;
    dirty = 1;
    if (!ask_yes) return;
    switch (ask_for) {
        case R_RESET:    psx_do(DO_RESET, 0, NULL); depth = 0; break;
        case R_STOP:     psx_do(DO_STOP, 0, NULL); break;
        case R_DEFAULTS: options_defaults(); options_save(); build(); break;
        case R_BTPAIRED: bt_forget(); build(); break;
        case R_BEFORE:   options_save(); bm_upd_ask_back(); push(UPDATE); break;
        case R_OFF:      options_save(); menu_action(ACT_POWER_OFF); break;
        case R_RESTART:  options_save(); menu_action(ACT_RESTART_PI); break;
    }
}

static void
text_done(void)
{
    depth--;
    dirty = 1;
    if (text_for == R_SHAREPW) { if (text[0]) bm_net_set_smb_password(text); }
    else {
        bm_wlan_request_join(net_name, text, text[0] != 0);
        while (depth > 0) depth--;
    }
}

/* ---------------- keys and controllers ---------------- */

enum { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_CROSS, K_CIRCLE, K_SQUARE, K_TRIANGLE, K_L1, K_R1, K_L2, K_R2, K_START, K_HOME };

static int list_rows(void) { return 11; }

static void
move(int *v, int n, int d)
{
    *v = wrap(*v + d, n);
}

static void
press(int k)
{
    dirty = 1;
    if (bm_upd_busy()) {                        /* nothing else may happen then */
        if (bm_upd_state() == BM_UPD_DONE && k == K_CROSS) bm_upd_ask_restart();
        return;
    }
    if (psx_doing()) return;
    if (message[0] && k == K_CIRCLE) { message[0] = 0; return; }
    message[0] = 0;
    switch (top()) {
        case ASK:
            if (k == K_LEFT || k == K_RIGHT || k == K_UP || k == K_DOWN) ask_yes ^= 1;
            else if (k == K_CROSS) answered();
            else if (k == K_CIRCLE) depth--;
            return;
        case LIST:
            if (k == K_UP) move(&list_at, list_n, -1);
            else if (k == K_DOWN) move(&list_at, list_n, 1);
            else if (k == K_CROSS) listed();
            else if (k == K_CIRCLE || k == K_LEFT) depth--;
            else if (k == K_HOME || k == K_START) { depth--; close_menu(); }
            return;
        case STATES:
            if (k == K_LEFT) move(&slot, SLOTS, -1);
            else if (k == K_RIGHT) move(&slot, SLOTS, 1);
            else if (k == K_UP || k == K_DOWN) move(&slot, SLOTS, SLOTS / 2);
            else if (k == K_CIRCLE) depth--;
            else if (k == K_CROSS) {
                if (saving) psx_do(DO_SAVE, slot, NULL);
                else if (has[slot]) psx_do(DO_LOAD, slot, NULL);
            }
            return;
        case NETS: {
            int n = bm_wlan_count();
            if (k == K_UP) move(&slot, n, -1);
            else if (k == K_DOWN) move(&slot, n, 1);
            else if (k == K_CIRCLE || k == K_LEFT) { depth--; slot = 0; }
            else if (k == K_SQUARE) bm_wlan_request_scan();
            else if (k == K_CROSS && slot < n) {
                const bm_wlan_net_t *w = bm_wlan_net(slot);
                char ssid[33] = "", pw[65] = "";
                snprintf(net_name, sizeof net_name, "%s", w->ssid);
                if (!w->secure) { bm_wlan_request_join(net_name, "", 0); depth--; return; }
                if (!bm_wlan_cfg_saved(ssid, pw) || strcmp(ssid, net_name)) pw[0] = 0;
                char t[80];
                snprintf(t, sizeof t, T("Kennwort für %s", "Password for %s"), net_name);
                write_text(R_NETNAME, t, pw);
            }
            return;
        }
        case WRITE: {
            size_t n = strlen(text);
            if (k == K_LEFT) move(&key_x, 10, -1);
            else if (k == K_RIGHT) move(&key_x, 10, 1);
            else if (k == K_UP) move(&key_y, 4, -1);
            else if (k == K_DOWN) move(&key_y, 4, 1);
            else if (k == K_CROSS && n < sizeof text - 1) { text[n] = keys[key_set][key_y][key_x]; text[n + 1] = 0; }
            else if (k == K_SQUARE) { if (n) text[n - 1] = 0; }
            else if (k == K_TRIANGLE) key_set = (key_set + 1) % 3;
            else if (k == K_CIRCLE) depth--;
            else if (k == K_START) text_done();
            return;
        }
        case UPDATE: {
            int st = bm_upd_state();
            if (k == K_UP) upd_top--;
            else if (k == K_DOWN) upd_top++;
            else if (k == K_L2) upd_top -= UPD_ROWS - 1;
            else if (k == K_R2) upd_top += UPD_ROWS - 1;
            else if (k == K_CIRCLE || k == K_LEFT) { depth--; build(); }
            else if (k == K_CROSS) {
                if (st == BM_UPD_NEW) { options_save(); bm_upd_ask_start(); }
                else if (st == BM_UPD_FAILED) bm_upd_ask_check();
                else if (st != BM_UPD_CHECK) { depth--; build(); }
            }
            return;
        }
        case ASSIGN: return;                    /* see menu_pads() */
        case MAIN: break;
        default: return;
    }
    if (k == K_HOME || k == K_START) { close_menu(); return; }
    if (k == K_L1 || k == K_R1) { go_area(area + (k == K_R1 ? 1 : area == A_GAMES && !psx_running() ? -2 : -1)); return; }
    if (!inside) {
        if (k == K_UP || k == K_DOWN) go_area(area + (k == K_DOWN ? 1 : area == A_GAMES && !psx_running() ? -2 : -1));
        else if (k == K_RIGHT || k == K_CROSS) inside = 1;
        else if (k == K_CIRCLE) close_menu();
        return;
    }
    int n = area == A_GAMES ? ngames : nrows;
    if (k == K_UP) move(&at, n, -1);
    else if (k == K_DOWN) move(&at, n, 1);
    else if (k == K_CIRCLE || k == K_LEFT) inside = 0;      /* left and right only lead from one place to another */
    else if (area == A_GAMES) {
        int page = list_rows() - 1;
        if (k == K_L2) at = at > page ? at - page : 0;
        else if (k == K_R2) at = at + page < n ? at + page : n ? n - 1 : 0;
        else if (k == K_CROSS) run_game(at);
        else if (k == K_SQUARE) { find_games(); build(); }
        else if (k == K_TRIANGLE) {             /* on to the next first letter */
            int a = at;
            while (n && (a = (a + 1) % n) != at && !strncasecmp(games[a].name, games[at].name, 1)) ;
            at = a;
        }
    } else if (at < n && k == K_CROSS) act(rows[at]);
}

static uint32_t keyboard;               /* what is held on it: bits FN_ */

static int
key_fn(unsigned scan)
{
    for (int i = 0; i < PAD_FUNCTIONS; i++) if (options.keys[i] == (int) scan) return i;
    return scan == 0x11C ? key_fn(0x1C) : -1;           /* both Enter keys do the same */
}

int
menu_key(int down, unsigned scan)
{
    static int shift, ctrl, altgr;
    if (scan == 0x2A || scan == 0x36) shift = down;
    if (scan == 0x1D || scan == 0x11D) ctrl = down;
    if (scan == 0x138) altgr = down;
    int f = key_fn(scan);
    if (f >= 0) keyboard = down && depth < 0 ? keyboard | 1u << f : keyboard & ~(1u << f);
    if (!down) return 0;
    if (depth < 0) {
        if (scan == 0x57 || scan == 0x58 || scan == 0x01) { keyboard = 0; open_menu(); return 1; }     /* F11, F12, Esc */
        return 0;
    }
    (void) ctrl;
    if (top() == WRITE) {                                               /* a real keyboard writes too */
        static const char de[2][60] = { "\0\0" "1234567890\0\0\0\0qwertzuiop\0+\0\0asdfghjkl\0\0\0\0#yxcvbnm,.-\0\0\0 ",
                                        "\0\0" "!\"\0$%&/()=?\0\0\0QWERTZUIOP\0*\0\0ASDFGHJKL\0\0\0\0'YXCVBNM;:_\0\0\0 " };
        static const char us[2][60] = { "\0\0" "1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;'`\0\\zxcvbnm,./\0\0\0 ",
                                        "\0\0" "!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0\0\0 " };
        size_t n = strlen(text);
        char   c = scan < 58 ? T(de, us)[shift][scan] : 0;
        if (altgr && !options.language) c = scan == 0x10 ? '@' : scan == 0x1B ? '~' : scan == 8 ? '{' : scan == 9 ? '[' : scan == 10 ? ']' : scan == 11 ? '}' : scan == 12 ? '\\' : scan == 0x56 ? '|' : 0;
        dirty = 1;
        if (scan == 0x01) depth--;
        else if (scan == 0x1C || scan == 0x11C) text_done();
        else if (scan == 0x0E) { if (n) text[n - 1] = 0; }
        else if (c && n < sizeof text - 1) { text[n] = c; text[n + 1] = 0; }
        return 1;
    }
    if (top() == ASSIGN) { if (scan == 0x01) { depth--; dirty = 1; } else if (as_slot == KEYBOARD && scan != 0x57 && scan != 0x58) as_key = scan; return 1; }
    switch (scan) {
        case 0x148: press(K_UP); break;
        case 0x150: press(K_DOWN); break;
        case 0x14B: press(K_LEFT); break;
        case 0x14D: press(K_RIGHT); break;
        case 0x1C: case 0x11C: case 0x2D: press(K_CROSS); break;
        case 0x01: case 0x0E: case 0x2E: press(K_CIRCLE); break;
        case 0x149: press(K_L2); break;
        case 0x151: press(K_R2); break;
        case 0x10: press(K_L1); break;
        case 0x13: press(K_R1); break;
        case 0x0F: press(shift ? K_L1 : K_R1); break;
        case 0x1F: press(K_SQUARE); break;
        case 0x20: press(K_TRIANGLE); break;
        case 0x57: case 0x58: press(K_HOME); break;
    }
    return 1;
}

pad_t pads[PAD_SLOTS];
void
pad_set(int s, int there, uint32_t bits, int x, int y)
{
    if (s < 0 || s >= PAD_SLOTS) return;
    if (pads[s].there != !!there) dirty = 1;
    pads[s].there = !!there;
    pads[s].bits  = there ? bits : 0;
    pads[s].x     = there ? x : 0;
    pads[s].y     = there ? y : 0;
    if (!there) pads[s].rx = pads[s].ry = 0;
}
void
pad_set_right(int s, int known, int rx, int ry)
{
    if (s < 0 || s >= PAD_SLOTS) return;
    pads[s].known = known;
    pads[s].rx    = rx;
    pads[s].ry    = ry;
}
void pad_set_name(int s, const char *name) { if (s >= 0 && s < PAD_SLOTS) snprintf(pads[s].name, sizeof pads[s].name, "%.31s", name); }
int  pad_there(void) { for (int i = 0; i < PAD_SLOTS; i++) if (pads[i].there) return 1; return 0; }

/* the controllers in their order are the players */
static int
player_slot(int player)
{
    int n = player ^ (options.swap && 1);
    for (int i = 0; i < PAD_SLOTS; i++) if (pads[i].there && n-- == 0) return i;
    return -1;
}

static int
find_map(const char *name)
{
    for (int m = 0; name[0] && m < PAD_MAPS; m++) if (!strcmp(options.mapname[m], name)) return m;
    return -1;
}

/* what is held on a controller, as buttons of the PlayStation: bits FN_ */
static uint32_t
functions(const pad_t *p, int stick)
{
    static const signed char known[PAD_FUNCTIONS] = { 18, 19, 16, 17, 0, 1, 2, 3, 4, 5, 6, 7, 10, 11, 8, 9 };
    /* most adapters for PlayStation controllers: 1 triangle, 2 circle, 3 cross, 4 square, L2 R2 L1 R1, select, start */
    static const signed char adapter[PAD_FUNCTIONS] = { 18, 19, 16, 17, 2, 1, 3, 0, 6, 7, 4, 5, 10, 11, 8, 9 };
    int m = find_map(p->name);
    const signed char *map = m >= 0 ? options.map[m] : p->known ? known : adapter;
    uint32_t bits = p->bits, f = 0;
    if (stick) {
        if (p->x < -16000) bits |= PAD_LEFT;
        if (p->x > 16000) bits |= PAD_RIGHT;
        if (p->y < -16000) bits |= PAD_UP;
        if (p->y > 16000) bits |= PAD_DOWN;
    }
    for (int i = 0; i < PAD_FUNCTIONS; i++) if (map[i] >= 0 && bits >> map[i] & 1) f |= 1u << i;
    return f;
}

static void
assign_step(void)
{
    static uint32_t seen;
    static int      free_now;
    uint64_t now = px_micros();
    if (as_slot == KEYBOARD) {
        int k = as_key;
        as_key = 0;
        if (!as_until) { as_until = now + AS_SECONDS * 1000000; dirty = 1; }
        static int left;
        int l = (int) ((as_until - now) / 1000000);
        if (l != left) { left = l; dirty = 1; }
        for (int i = 0; k && i < as_fn; i++) if (as_keys[i] == k) return;       /* has one already */
        if (!k && now < as_until) return;
        as_map[as_fn]  = k ? 1 : -1;
        as_keys[as_fn] = k;
        as_until = 0;
        if (++as_fn < PAD_FUNCTIONS) return;
        int some = 0;
        for (int i = 0; i < PAD_FUNCTIONS; i++) some += as_keys[i] > 0;
        if (some >= 6) {
            memcpy(options.keys, as_keys, sizeof options.keys);
            options_save();
            say(T("Tasten gespeichert.", "Keys saved."));
        }
        depth--;
        swallow = ~0u;
        return;
    }
    const pad_t    *p = &pads[as_slot];
    uint32_t bits = p->bits;
    if (p->x < -20000) bits |= PAD_LEFT;
    if (p->x > 20000) bits |= PAD_RIGHT;
    if (p->y < -20000) bits |= PAD_UP;
    if (p->y > 20000) bits |= PAD_DOWN;

    if (!p->there) { depth--; dirty = 1; return; }
    if (!as_until) { as_until = now + AS_SECONDS * 1000000; free_now = 0; seen = bits; dirty = 1; }
    if (!bits) free_now = 1;
    static int left;
    int l = (int) ((as_until - now) / 1000000);
    if (l != left) { left = l; dirty = 1; }
    int got = -1;
    if (free_now && bits)
        for (int b = 0; b < PAD_BITS; b++) if ((bits & ~seen) >> b & 1 && got < 0) got = b;
    seen = bits;
    if (got < 0 && now < as_until) return;
    for (int i = 0; got >= 0 && i < as_fn; i++) if (as_map[i] == got) { free_now = 0; return; }     /* has one already */
    as_map[as_fn] = got;
    as_until = 0;
    if (++as_fn < PAD_FUNCTIONS) return;

    int m = find_map(as_name), some = 0;
    for (int i = 0; i < PAD_FUNCTIONS; i++) some += as_map[i] >= 0;
    for (int i = 0; m < 0 && i < PAD_MAPS; i++) if (!options.mapname[i][0]) m = i;
    if (m < 0) m = PAD_MAPS - 1;
    if (some >= 6) {                            /* else nobody was there */
        snprintf(options.mapname[m], sizeof options.mapname[0], "%s", as_name[0] ? as_name : "?");
        memcpy(options.map[m], as_map, sizeof as_map);
        options_save();
        say(T("Belegung gespeichert.", "Buttons saved."));
    }
    depth--;
    swallow = ~0u;
}

void
menu_pads(void)
{
    static uint32_t was;
    static uint64_t again, both;
    static uint32_t asked;                      /* slots that have been offered to be set up */
    uint64_t now = px_micros();
    uint32_t all = 0;
    int      home = 0;

    if (top() == ASSIGN) { assign_step(); was = ~0u; return; }
    for (int i = 0; i < PAD_SLOTS; i++) {
        if (!pads[i].there) { asked &= ~(1u << i); continue; }
        /* a controller nobody knows: the first press asks for its buttons, once */
        if (depth >= 0 && !pads[i].known && pads[i].name[0] && (pads[i].bits & 0xFFFF) && find_map(pads[i].name) < 0 && !(asked >> i & 1) && !psx_doing()) {
            asked |= 1u << i;
            start_assign(i);
            return;
        }
        all |= functions(&pads[i], 1);
        home |= pads[i].known && (pads[i].bits & PAD_HOME);
    }
    const uint32_t start_select = 1u << FN_START | 1u << FN_SELECT;
    if ((all & start_select) == start_select) { if (!both) both = now; if (now - both > 60000) home = 1; }
    else both = 0;
    static int home_was;
    int hit_home = home && !home_was;
    home_was = home;

    if (depth < 0) {
        swallow &= all;
        int mouse = mouse_port();
        for (int pl = 0; pl < 2; pl++) {
            struct psx_input in = { 0 };
            int      who = mouse == 0 ? pl - 1 : pl;            /* with the mouse in front, everybody moves one on */
            int      s = who < 0 || mouse == pl ? -1 : player_slot(who);
            uint32_t f = who >= 0 && mouse != pl && options.keyboard == who + 1 ? keyboard : 0;
            if (s >= 0) {
                f    |= functions(&pads[s], options.padtype[pl] == PADTYPE_DIGITAL) & ~swallow;
                in.lx = pads[s].x; in.ly = pads[s].y; in.rx = pads[s].rx; in.ry = pads[s].ry;
            }
            static const unsigned char id[PAD_FUNCTIONS] = {
                RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
                RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X,
                RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
                RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3, RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START };
            for (int i = 0; i < PAD_FUNCTIONS; i++) if (f >> i & 1) in.bits |= 1u << id[i];
            in.mouse = mouse == pl;
            in.there = pl == 0 || s >= 0 || in.mouse || (who >= 0 && options.keyboard == who + 1);
            psx_input[pl].bits = in.bits;
            psx_input[pl].lx = in.lx; psx_input[pl].ly = in.ly; psx_input[pl].rx = in.rx; psx_input[pl].ry = in.ry;
            psx_input[pl].there = in.there; psx_input[pl].mouse = in.mouse;
        }
        if (hit_home) { swallow = ~0u; open_menu(); was = ~0u; }
        return;
    }
    if (hit_home) { was = ~0u; swallow = ~0u; press(K_HOME); return; }
    swallow = ~0u;
    if (home) return;
    if (was == ~0u) { if (all) return; was = 0; }           /* first let go */
    static const unsigned char key[PAD_FUNCTIONS] = { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_CROSS, K_CIRCLE, K_SQUARE, K_TRIANGLE,
                                                      K_L1, K_R1, K_L2, K_R2, 255, 255, 255, K_START };
    uint32_t hit = all & ~was, dirs = 15;
    if (hit & dirs) again = now + 400000;
    else if ((all & dirs) && now >= again) { hit |= all & dirs; again = now + 80000; }
    /* start alone acts when it is let go: with select it is the menu button */
    uint32_t gone = was & ~all;
    was = all;
    for (int i = 0; i < FN_START; i++) if (hit >> i & 1 && key[i] != 255) press(key[i]);
    if ((gone >> FN_START & 1) && !(all >> FN_SELECT & 1)) press(K_START);
}

/* ---- the mouse: a pointer in the menu, in a game the PlayStation's own mouse ---- */

enum { Z_AREA, Z_ROW, Z_STATE, Z_NET, Z_KEY, Z_ANSWER, Z_ITEM, Z_ERASE, Z_DONE, Z_PRESS };
static struct { short x, y, w, h; int what, i; } zones[96];     /* what can be clicked, as it was drawn last */
static int      nzones, mouse_x = W / 2, mouse_y = H / 2;
static uint64_t mouse_seen;             /* the pointer goes when it rests */
#define POINTER_TIME 6000000

volatile struct psx_mouse psx_mouse;

static void
zone(int x, int y, int w, int h, int what, int i)
{
    if (nzones < (int) (sizeof zones / sizeof *zones)) zones[nzones++] = (__typeof__(zones[0])) { x, y, w, h, what, i };
}

/* where the PlayStation mouse is plugged in: 0, 1; -1: nowhere */
static int
mouse_port(void)
{
    if (!mouse_there || !options.mouse) return -1;
    if (options.mouse == 1) return 0;
    return player_slot(1) >= 0 || options.keyboard == 2 ? -1 : 1;
}

static void
point_at(int z, int click)
{
    int i = zones[z].i, was_at = at, was_in = inside, was_list = list_at, was_slot = slot, was_yes = ask_yes, was_key = key_y * 10 + key_x;
    switch (zones[z].what) {
        case Z_AREA:
            if (!click) return;
            if (i != area) go_area(i);
            inside = 1;
            dirty  = 1;
            return;
        case Z_ROW:    at = i; inside = 1; break;
        case Z_STATE:
        case Z_NET:    slot = i; break;
        case Z_KEY:    key_x = i % 10; key_y = i / 10; break;
        case Z_ANSWER: ask_yes = i; break;
        case Z_ITEM:   list_at = i; break;
        case Z_ERASE:  if (click) press(K_SQUARE); return;
        case Z_DONE:   if (click) press(K_START); return;
        case Z_PRESS:  if (click) press(i); return;
    }
    if (was_at != at || was_in != inside || was_list != list_at || was_slot != slot || was_yes != ask_yes || was_key != key_y * 10 + key_x) dirty = 1;
    if (click) press(K_CROSS);
}

void
menu_mouse(int there, int dx, int dy, int wheel, unsigned buttons)
{
    static unsigned was, held;          /* held: still down from the menu, not for the game */
    static int      rest_x, rest_y, moved;
    static uint64_t drawn;
    static const int speed[MOUSE_SPEEDS] = { 1, 2, 4, 6, 9 };           /* quarters */
    uint64_t now = px_micros();
    unsigned hit = buttons & ~was;

    was = buttons;
    if (there != mouse_there) { mouse_there = there; dirty = 1; }
    if (depth < 0) {
        held &= buttons;
        psx_mouse.buttons = buttons & 3 & ~held;
        if (dx || dy) {
            rest_x += dx * speed[options.mousespeed]; rest_y += dy * speed[options.mousespeed];
            __atomic_fetch_add(&psx_mouse.dx, rest_x / 4, __ATOMIC_RELAXED);
            __atomic_fetch_add(&psx_mouse.dy, rest_y / 4, __ATOMIC_RELAXED);
            rest_x %= 4; rest_y %= 4;
        }
        if (hit & 4) { swallow = ~0u; open_menu(); }
        return;
    }
    held = ~0u;
    psx_mouse.buttons = 0;
    psx_mouse.dx = psx_mouse.dy = 0;
    if (dx || dy) {
        mouse_x += dx; mouse_y += dy;
        mouse_x = mouse_x < 0 ? 0 : mouse_x > W - 1 ? W - 1 : mouse_x;
        mouse_y = mouse_y < 0 ? 0 : mouse_y > H - 1 ? H - 1 : mouse_y;
        mouse_seen = now;
        moved = 1;
    }
    if (mouse_seen && now - mouse_seen > POINTER_TIME) { mouse_seen = 0; dirty = 1; }
    if (top() == ASSIGN) { if (hit & 2) { depth--; dirty = 1; } return; }
    if ((moved && now - drawn > 20000) || (hit & 1)) {
        drawn = now;
        if (moved) dirty = 1;
        moved = 0;
        if (!psx_doing()) {
            int z = nzones - 1;
            while (z >= 0 && (mouse_x < zones[z].x || mouse_y < zones[z].y || mouse_x >= zones[z].x + zones[z].w || mouse_y >= zones[z].y + zones[z].h)) z--;
            if (z >= 0) point_at(z, hit & 1);
            else if ((hit & 1) && top() == LIST) press(K_CIRCLE);       /* beside the list */
            if (hit & 1) return;                                        /* the zones belong to what was on the screen */
        }
    }
    for (; wheel > 0; wheel--) if (top() == STATES) press(K_LEFT); else press(K_UP);
    for (; wheel < 0; wheel++) if (top() == STATES) press(K_RIGHT); else press(K_DOWN);
    if (hit & 2) press(K_CIRCLE);
    else if (hit & 4) press(K_HOME);
}

/* ---------------- drawing the screens ---------------- */

static void
pointer(void)
{
    static const char *const shape[] = { "1", "11", "121", "1221", "12221", "122221", "1222221", "12222221", "122222221", "1222222221", "12222211111", "12212221", "121 12221",
                                         "11  12221", "1    12221", "     12221", "      111" };
    for (int j = 0; j < (int) (sizeof shape / sizeof *shape) * 2; j++)
        for (int i = 0; shape[j / 2][i / 2]; i++) {
            int x = mouse_x + i, y = mouse_y + j, c = shape[j / 2][i / 2];
            if (c != ' ' && x < W && y < H) px[y * W + x] = c == '1' ? 0x101010 : 0xFFFFFF;
        }
}

#define SIDE 236
static const char *const area_symbol[AREAS] = { SYM_RIGHT, SYM_CROSS, SYM_SQUARE, SYM_CIRCLE, SYM_TRIANGLE, SYM_SQUARE, SYM_CIRCLE, SYM_TRIANGLE };

static void
hints(const char *s)
{
    print(0, 32, H - 40, s, DIM, W - 64);
}

static int row_y, row_h;                /* where the row of the cursor is */

static void
draw_main(void)
{
    char b[220];
    print(2, 30, 18, "PiPSX", PICK, 0);
    int x = 40 + width(2, "PiPSX");
    static const char *const s[4] = { SYM_TRIANGLE, SYM_CIRCLE, SYM_CROSS, SYM_SQUARE };
    for (int i = 0; i < 4; i++) x = print(0, x + 7, 34, s[i], TEXT, 0);
    if (psx_running()) {
        int w = width(1, psx_title()), max = W - x - 80;
        print(1, w > max ? x + 40 : W - 32 - w, 28, psx_title(), DIM, max);
    }
    int y = 92;
    for (int a = 0; a < AREAS; a++) {
        if (a == A_GAME && !psx_running()) continue;
        if (a == area) box(20, y, SIDE - 28, 50, 12, inside ? ROW : PICK, 256);
        zone(20, y, SIDE - 28, 56, Z_AREA, a);
        print(1, 38, y + 9, area_symbol[a], a == area && !inside ? DARK : TEXT, 0);
        print(1, 74, y + 9, area_name(a), a == area ? inside ? TEXT : DARK : DIM, 0);
        y += 56;
    }
    int x0 = SIDE, w = W - SIDE - 24, h = H - 92 - 62;
    box(x0, 92, w, h, 16, PANEL, 190);
    if (area == A_GAMES) {
        int n = list_rows(), rh = 50;
        if (at < first) first = at;
        if (at >= first + n) first = at - n + 1;
        for (int i = 0; i < n && first + i < ngames; i++) {
            int k = first + i, yy = 100 + i * rh, on = inside && k == at;
            if (on) box(x0 + 8, yy, w - 28, rh - 4, 10, PICK, 256);
            zone(x0 + 8, yy, w - 28, rh, Z_ROW, k);
            print(1, x0 + 26, yy + 7, games[k].name, on ? DARK : TEXT, w - 70);
        }
        if (ngames > n) {
            int t = h - 24, k = t * n / ngames < 24 ? 24 : t * n / ngames;
            box(x0 + w - 14, 104, 5, t, 2, ROW, 256);
            box(x0 + w - 14, 104 + (t - k) * first / (ngames - n), 5, k, 2, PICK, 256);
        }
        if (!ngames) {
            middle(1, x0 + w / 2, 300, T("Noch keine Spiele da.", "No games yet."), TEXT);
            middle(0, x0 + w / 2, 346, T("Spiele in den Ordner games auf der Karte kopieren:", "Copy games to the folder games on the card:"), DIM);
            middle(0, x0 + w / 2, 374, ".chd  .cue + .bin  .pbp  .iso  .m3u  .exe", DIM);
            middle(0, x0 + w / 2, 402, T("Am PC, oder ohne Umstecken übers Netzwerk: Bereich Netzwerk, WLAN.", "With a PC, or without moving the card: Network, WLAN."), DIM);
        }
        snprintf(b, sizeof b, T(SYM_CROSS " Starten   " SYM_CIRCLE " Bereiche   " SYM_TRIANGLE " nächster Buchstabe   " SYM_SQUARE " neu einlesen   L2/R2 blättern",
                                SYM_CROSS " Start   " SYM_CIRCLE " Areas   " SYM_TRIANGLE " next letter   " SYM_SQUARE " read again   L2/R2 page"));
        hints(b);
        return;
    }
    int rh = nrows > 11 ? h / nrows : 50;
    if (rh > 50) rh = 50;
    for (int i = 0; i < nrows; i++) {
        int yy = 100 + i * rh, on = inside && i == at, change, face = rh < 40 ? 0 : 1, in = (rh - 4 - px_faces[face].height) / 2;
        uint32_t c = on ? DARK : TEXT;
        if (on) box(x0 + 8, yy, w - 16, rh - 4, 10, PICK, 256);
        zone(x0 + 8, yy, w - 16, rh, Z_ROW, i);
        const char *v = value(rows[i], &change);
        int e = print(face, x0 + 26, yy + in, label(rows[i]), c, 0), r = x0 + w - 26, room = r - e - 24 - 26, n;
        if (!v[0]) continue;
        /* a small arrow: there is a list */
        if (rows[i] == R_LEVEL || rows[i] == R_DISC || choice(rows[i], &n)) right(face, r, yy + in, SYM_DOWN, on ? DARK : DIM);
        r -= 26;
        int vw = width(face, v);
        if (vw > room) vw = room;
        print(face, r - vw, yy + in, v, on ? DARK : change ? BLUE : DIM, room);
        if (on) row_y = yy, row_h = rh;
    }
    snprintf(b, sizeof b, psx_running() ? T(SYM_CROSS " Auswählen   " SYM_CIRCLE " oder " SYM_LEFT " Zurück   L1/R1 Bereich   Start: weiterspielen",
                                            SYM_CROSS " Select   " SYM_CIRCLE " or " SYM_LEFT " Back   L1/R1 area   Start: resume")
                                        : T(SYM_CROSS " Auswählen   " SYM_CIRCLE " oder " SYM_LEFT " Zurück   L1/R1 Bereich",
                                            SYM_CROSS " Select   " SYM_CIRCLE " or " SYM_LEFT " Back   L1/R1 area"));
    hints(b);
}

static void
draw_states(void)
{
    char b[60];
    print(2, 30, 18, saving ? T("Spielstand sichern", "Save state") : T("Spielstand laden", "Load state"), PICK, 0);
    for (int i = 0; i < SLOTS; i++) {
        int x = 32 + i % 5 * 180, y = 120 + i / 5 * 250, on = i == slot;
        box(x - 8, y - 8, THUMB_W + 16, THUMB_H + 62, 14, on ? PICK : PANEL, on ? 256 : 190);
        zone(x - 8, y - 8, THUMB_W + 16, THUMB_H + 62, Z_STATE, i);
        if (has[i])
            for (int j = 0; j < THUMB_H; j++)
                for (int k = 0; k < THUMB_W; k++) {
                    uint32_t c = thumb[i][j * THUMB_W + k];
                    px[(y + j) * W + x + k] = (c & 0xF800) << 8 | (c & 0x07E0) << 5 | (c & 0x1F) << 3;
                }
        else { box(x, y, THUMB_W, THUMB_H, 6, DARK, 256); middle(0, x + THUMB_W / 2, y + 48, T("leer", "empty"), DIM); }
        snprintf(b, sizeof b, T("Platz %d", "Slot %d"), i + 1);
        print(0, x + 4, y + THUMB_H + 4, b, on ? DARK : TEXT, 0);
        if (has[i] && when[i]) {
            time_t t = when[i];
            struct tm tm;
            gmtime_r(&t, &tm);
            strftime(b, sizeof b, T("%d.%m. %H:%M", "%d %b %H:%M"), &tm);
            print(0, x + 4, y + THUMB_H + 26, b, on ? DARK : DIM, 0);
        }
    }
    hints(saving ? T(SYM_CROSS " Hier sichern   " SYM_CIRCLE " Zurück", SYM_CROSS " Save here   " SYM_CIRCLE " Back") : T(SYM_CROSS " Laden   " SYM_CIRCLE " Zurück", SYM_CROSS " Load   " SYM_CIRCLE " Back"));
}

static void
draw_nets(void)
{
    int n = bm_wlan_count();
    print(2, 30, 18, T("WLAN wählen", "Choose a network"), PICK, 0);
    box(24, 92, W - 48, H - 154, 16, PANEL, 190);
    if (slot >= n) slot = n ? n - 1 : 0;
    int f = slot > 9 ? slot - 9 : 0;
    for (int i = 0; i < 11 && f + i < n; i++) {
        const bm_wlan_net_t *w = bm_wlan_net(f + i);
        int y = 100 + i * 50, on = f + i == slot, bars = w->rssi > -55 ? 4 : w->rssi > -67 ? 3 : w->rssi > -78 ? 2 : 1;
        if (on) box(32, y, W - 64, 46, 10, PICK, 256);
        zone(32, y, W - 64, 50, Z_NET, f + i);
        print(1, 50, y + 7, w->ssid, on ? DARK : TEXT, W - 340);
        if (w->secure) right(0, W - 110, y + 12, T("mit Kennwort", "password"), on ? DARK : DIM);
        for (int k = 0; k < 4; k++) box(W - 90 + k * 11, y + 32 - k * 6, 7, 6 + k * 6, 2, k < bars ? GREEN : ROW, 256);
    }
    if (!n) middle(1, W / 2, 300, net_state(), DIM);
    hints(T(SYM_CROSS " Verbinden   " SYM_SQUARE " neu suchen   " SYM_CIRCLE " Zurück", SYM_CROSS " Connect   " SYM_SQUARE " search again   " SYM_CIRCLE " Back"));
}

static void
draw_write(void)
{
    char c[2] = { 0, 0 };
    print(2, 30, 18, text_title, PICK, W - 60);
    box(80, 110, W - 160, 64, 12, DARK, 256);
    int w = width(1, text), x = print(1, w > W - 220 ? W - 110 - w : 100, 126, text, TEXT, 0);
    box(80 - 60, 110, 60, 64, 0, BACK1, 256);
    box(x + 2, 124, 3, 34, 1, BLUE, 256);
    if (mouse_there) {
        box(W - 76, 114, 56, 56, 12, ROW, 256); middle(1, W - 48, 126, "OK", TEXT); zone(W - 76, 110, 60, 64, Z_DONE, 0);
        box(20, 114, 56, 56, 12, ROW, 256); middle(1, 48, 126, SYM_LEFT, TEXT); zone(16, 110, 60, 64, Z_ERASE, 0);
    }
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 10; i++) {
            int xx = 90 + i * 79, y = 220 + j * 88, on = i == key_x && j == key_y;
            box(xx, y, 70, 76, 12, on ? PICK : ROW, 256);
            zone(xx, y, 70, 76, Z_KEY, j * 10 + i);
            c[0] = keys[key_set][j][i];
            if (c[0] == ' ') middle(0, xx + 35, y + 26, T("leer", "space"), on ? DARK : TEXT);
            else middle(2, xx + 35, y + 14, c, on ? DARK : TEXT);
        }
    hints(T(SYM_CROSS " Schreiben   " SYM_SQUARE " Löschen   " SYM_TRIANGLE " ABC / abc / #+?   " SYM_CIRCLE " Abbrechen   Start: fertig",
            SYM_CROSS " Write   " SYM_SQUARE " Delete   " SYM_TRIANGLE " ABC / abc / #+?   " SYM_CIRCLE " Cancel   Start: done"));
}

static void
draw_assign(void)
{
    static const char *const de[PAD_FUNCTIONS] = { SYM_UP " hoch", SYM_DOWN " runter", SYM_LEFT " links", SYM_RIGHT " rechts", SYM_CROSS " Kreuz", SYM_CIRCLE " Kreis",
        SYM_SQUARE " Quadrat", SYM_TRIANGLE " Dreieck", "L1", "R1", "L2", "R2", "L3", "R3", "Select", "Start" };
    static const char *const names_en[PAD_FUNCTIONS] = { SYM_UP " up", SYM_DOWN " down", SYM_LEFT " left", SYM_RIGHT " right", SYM_CROSS " cross", SYM_CIRCLE " circle",
        SYM_SQUARE " square", SYM_TRIANGLE " triangle", "L1", "R1", "L2", "R2", "L3 (left stick)", "R3 (right stick)", "Select", "Start" };
    char b[100];
    const char *n = options.language ? names_en[as_fn] : as_fn == FN_L3 ? "L3 (linker Stick)" : as_fn == FN_R3 ? "R3 (rechter Stick)" : de[as_fn];
    print(2, 30, 18, T("Tasten zuweisen", "Assign buttons"), PICK, 0);
    box(160, 190, W - 320, 330, 20, PANEL, 220);
    middle(0, W / 2, 212, as_name, DIM);
    middle(1, W / 2, 262, as_slot == KEYBOARD ? T("Drücke auf der Tastatur:", "Press on the keyboard:") : T("Drücke am Controller:", "Press on the controller:"), TEXT);
    middle(2, W / 2, 318, n, TEXT);
    int left = as_until ? (int) ((as_until - px_micros()) / 1000000) + 1 : AS_SECONDS;
    snprintf(b, sizeof b, T("Gibt es die Taste nicht: %d s warten", "No such button: wait %d s"), left > AS_SECONDS ? AS_SECONDS : left);
    middle(0, W / 2, 408, b, DIM);
    for (int i = 0; i < PAD_FUNCTIONS; i++) box(W / 2 - PAD_FUNCTIONS * 14 + i * 28 + 6, 466, 16, 8, 4, i < as_fn ? as_map[i] >= 0 ? GREEN : RED : i == as_fn ? PICK : ROW, 256);
}

static void
window(int w, int h)
{
    nzones = 0;
    for (int i = 0; i < W * H; i++) px[i] = mix(px[i], 0, 140);
    box((W - w) / 2, (H - h) / 2, w, h, 20, PANEL, 256);
}

static void
draw_ask(void)
{
    static const struct { int what; const char *de, *en; } q[] = {
        { R_RESET, "Das Spiel neu starten?", "Reset the game?" }, { R_STOP, "Das Spiel beenden?", "End the game?" },
        { R_DEFAULTS, "Alle Einstellungen auf Standard?", "All settings back to defaults?" }, { R_OFF, "Den Pi ausschalten?", "Switch the Pi off?" },
        { R_RESTART, "Den Pi neu starten?", "Restart the Pi?" }, { R_BTPAIRED, "Alle gekoppelten Controller vergessen?", "Forget all paired controllers?" },
        { R_BEFORE, "Zurück zur vorigen Version?", "Back to the version before?" } };
    window(560, 220);
    for (unsigned i = 0; i < sizeof q / sizeof *q; i++) if (q[i].what == ask_for) middle(1, W / 2, 286, T(q[i].de, q[i].en), TEXT);
    if (ask_for == R_BEFORE) middle(0, W / 2, 322, T("Spiele und Spielstände bleiben. Danach startet der Pi neu.", "Games and saved states stay. The Pi restarts after it."), DIM);
    if (ask_for == R_STOP || ask_for == R_RESET) middle(0, W / 2, 322, T("Was nicht gesichert ist, geht verloren.", "What is not saved is lost."), DIM);
    for (int i = 0; i < 2; i++) {
        int x = W / 2 - 190 + i * 200, on = i == ask_yes;
        box(x, 376, 180, 54, 12, on ? PICK : ROW, 256);
        zone(x, 376, 180, 54, Z_ANSWER, i);
        middle(1, x + 90, 387, i ? T("Ja", "Yes") : T("Nein", "No"), on ? DARK : TEXT);
    }
}

/* the choices of a row, below it or above */
static void
draw_list(void)
{
    char b[100];
    int  w = 200, rh = 44, h = list_n * rh + 16, now = -1, n, *v = choice(list_row, &n);
    now = list_row == R_LEVEL ? level() : list_row == R_DISC ? psx_disc() : v ? *v : -1;
    for (int i = 0; i < list_n; i++) { choice_text(list_row, i, b, sizeof b); if (width(1, b) + 84 > w) w = width(1, b) + 84; }
    int x = W - 24 - 12 - w, y = row_y + row_h;
    if (y + h > H - 56) y = row_y - h - 4 >= 80 ? row_y - h - 4 : H - 56 - h;
    if (y < 8) y = 8;
    nzones = 0;
    for (int i = 0; i < W * H; i++) px[i] = mix(px[i], 0, 90);
    box(x - 2, y - 2, w + 4, h + 4, 14, PICK, 256);
    box(x, y, w, h, 12, PANEL, 256);
    for (int i = 0; i < list_n; i++) {
        int yy = y + 8 + i * rh, on = i == list_at;
        if (on) box(x + 8, yy, w - 16, rh - 4, 9, PICK, 256);
        zone(x, yy, w, rh, Z_ITEM, i);
        if (i == now) box(x + 22, yy + 15, 10, 10, 5, GREEN, 256);       /* as it is */
        choice_text(list_row, i, b, sizeof b);
        print(1, x + 46, yy + (rh - 4 - px_faces[1].height) / 2, b, on ? DARK : TEXT, 0);
    }
    box(0, H - 48, W, 48, 0, BACK2, 256);
    hints(T(SYM_CROSS " Übernehmen   " SYM_CIRCLE " oder " SYM_LEFT " Zurück", SYM_CROSS " Take this   " SYM_CIRCLE " or " SYM_LEFT " Back"));
}

/* a text of the update, broken at the blanks: its rows from "from" on, n of them, are drawn at y. Returns how many it has */
#define UPD_H 26
static int
upd_rows(const char *l, int w, int x, int y, int from, int n)
{
    char     b[300];
    int      row = 0, in = *l == '-' ? 22 : 0;
    uint32_t c = *l == 'V' ? PICK : *l == 'H' ? BLUE : TEXT;
    for (l++; *l; row++) {
        int k = 0, good = 0;
        while (l[k] && k < (int) sizeof b - 1) {
            b[k] = l[k]; b[k + 1] = 0;
            if (k && width(0, b) > w - in) break;
            k++;
            if (!l[k] || l[k] == ' ') good = k;
        }
        if (!good) good = k ? k : 1;
        if (row >= from && row < from + n) {
            snprintf(b, sizeof b, "%.*s", good, l);
            if (in && !row) box(x + 6, y + (row - from) * UPD_H + 8, 7, 7, 3, PICK, 256);
            print(0, x + in, y + (row - from) * UPD_H, b, c, 0);
        }
        l += good;
        while (*l == ' ') l++;
    }
    return row;
}

static void
button(int x, int y, int w, const char *s, int k)
{
    box(x, y, w, 46, 12, PICK, 256);
    middle(1, x + w / 2, y + 7, s, DARK);
    zone(x, y, w, 46, Z_PRESS, k);
}

static void
draw_update(void)
{
    static const char *const ede[] = { "", "Keine Verbindung. Bitte im Bereich Netzwerk das WLAN einschalten.", "Keine Verbindung zu GitHub.", "Keine sichere Verbindung zu GitHub.", "GitHub antwortet nicht wie erwartet.",
        "Zu wenig Speicher.", "Die Karte lässt sich nicht lesen oder schreiben.", "Die Uhrzeit aus dem Internet fehlt noch.", "Das Paket ist beschädigt.",
        "Auf der Karte ist zu wenig Platz.", "Der Wechsel wurde nicht fertig. Bitte den Pi neu starten." };
    static const char *const een[] = { "", "No connection. Please switch WLAN on in the area Network.", "No connection to GitHub.", "No safe connection to GitHub.", "GitHub does not answer as expected.",
        "Not enough memory.", "The card can not be read or written.", "The time from the internet is still missing.", "The package is damaged.",
        "Not enough room on the card.", "The change was not finished. Please restart the Pi." };
    int         st = bm_upd_state(), x = 50, w = W - 100;
    const char *l;
    char        b[200];

    print(2, 30, 18, T("Update", "Update"), PICK, 0);
    box(24, 92, W - 48, H - 154, 16, PANEL, 220);
    if (st == BM_UPD_NEW || st == BM_UPD_FULL) {
        int all = 0, done = 0, y = 158;
        snprintf(b, sizeof b, T("v%s ist da. Neu seit v%s:", "v%s is there. New since v%s:"), bm_upd_version(), PX_VERSION);
        print(1, x, 106, b, TEXT, w);
        for (int i = 0; (l = bm_upd_line(i)); i++) all += upd_rows(l, w - 10, 0, 0, 0, 0);
        if (upd_top > all - UPD_ROWS) upd_top = all - UPD_ROWS;
        if (upd_top < 0) upd_top = 0;
        for (int i = 0; (l = bm_upd_line(i)); i++) {
            int from = upd_top > done ? upd_top - done : 0, row = done > upd_top ? done - upd_top : 0;
            if (row >= UPD_ROWS) break;
            done += upd_rows(l, w - 10, x, y + row * UPD_H, from, UPD_ROWS - row);
        }
        if (all > UPD_ROWS) {
            int t = UPD_ROWS * UPD_H, k = t * UPD_ROWS / all < 24 ? 24 : t * UPD_ROWS / all;
            box(W - 42, y, 5, t, 2, ROW, 256);
            box(W - 42, y + (t - k) * upd_top / (all - UPD_ROWS), 5, k, 2, PICK, 256);
        }
        if (st == BM_UPD_FULL) print(0, x, H - 88, T("Diese Version braucht das volle Image: bitte neu auf die Karte schreiben.", "This version needs the full image: please write it to the card."), RED, w);
        else {
            print(0, x, H - 88, bm_upd_settings_lost() ? T("Achtung: Die Einstellungen passen danach nicht mehr.", "Attention: the settings do not fit any more after it.")
                : T("Spiele, Spielstände und Einstellungen bleiben.", "Games, saved states and settings stay."), bm_upd_settings_lost() ? RED : DIM, w - 260);
            if (mouse_there) button(W - 290, H - 116, 220, T("Installieren", "Install"), K_CROSS);
        }
        hints(st == BM_UPD_FULL ? T(SYM_UP SYM_DOWN " Lesen   " SYM_CIRCLE " Zurück", SYM_UP SYM_DOWN " Read   " SYM_CIRCLE " Back")
                                : T(SYM_CROSS " Installieren   " SYM_UP SYM_DOWN " Lesen   " SYM_CIRCLE " Zurück", SYM_CROSS " Install   " SYM_UP SYM_DOWN " Read   " SYM_CIRCLE " Back"));
        return;
    }
    if (st == BM_UPD_NONE) {
        snprintf(b, sizeof b, T("v%s ist die neueste Version.", "v%s is the newest version."), PX_VERSION);
        middle(1, W / 2, 300, b, TEXT);
        hints(T(SYM_CIRCLE " Zurück", SYM_CIRCLE " Back"));
    } else if (st == BM_UPD_FAILED) {
        int e = bm_upd_error();
        middle(1, W / 2, 260, T(ede, een)[e > 0 && e < (int) (sizeof ede / sizeof *ede) ? e : 0], RED);
        if (e != BM_UPDE_HALF) middle(0, W / 2, 312, T("Auf der Karte ist alles wie vorher.", "Everything on the card is as it was."), DIM);
        if (e == BM_UPDE_WLAN) middle(0, W / 2, 340, T("Ohne WLAN: \"Update PiPSX v....zip\" so, wie es ist, auf das Laufwerk PIPSX kopieren.", "Without WLAN: copy \"Update PiPSX v....zip\", as it is, to the drive PIPSX."), DIM);
        if (mouse_there) button(W / 2 - 110, 400, 220, T("Nochmal", "Try again"), K_CROSS);
        hints(T(SYM_CROSS " Nochmal   " SYM_CIRCLE " Zurück", SYM_CROSS " Try again   " SYM_CIRCLE " Back"));
    } else if (st == BM_UPD_DONE) {
        snprintf(b, sizeof b, T("v%s ist installiert.", "v%s is installed."), bm_upd_version());
        middle(1, W / 2, 270, b, GREEN);
        middle(0, W / 2, 322, T("Jetzt den Pi neu starten.", "Now restart the Pi."), TEXT);
        if (mouse_there) button(W / 2 - 110, 400, 220, T("Neu starten", "Restart"), K_CROSS);
        hints(T(SYM_CROSS " Neu starten", SYM_CROSS " Restart"));
    } else if (bm_upd_busy()) {
        int n = st == BM_UPD_QUIET ? 0 : bm_upd_percent(), t = 560;
        snprintf(b, sizeof b, st == BM_UPD_LOAD ? T("v%s wird heruntergeladen", "v%s: downloading") : T("v%s wird installiert", "v%s: installing"), bm_upd_version());
        middle(1, W / 2, 250, b, TEXT);
        box((W - t) / 2, 320, t, 18, 9, ROW, 256);
        if (n > 2) box((W - t) / 2, 320, t * n / 100, 18, 9, PICK, 256);
        snprintf(b, sizeof b, "%d %%", n);
        middle(0, W / 2, 352, b, DIM);
        middle(0, W / 2, 420, T("Bitte den Pi nicht ausschalten.", "Please do not switch the Pi off."), RED);
    } else middle(1, W / 2, 300, T("Frage bei GitHub nach ...", "Asking GitHub ..."), DIM);
}

void menu_say(const char *text) { say(text); }

void
menu_draw(uint32_t *pixels)
{
    px = pixels;
    memcpy(px, background(), W * H * 4);
    dirty = nzones = 0;
    int s = top();
    if (s == ASK) { draw_main(); draw_ask(); }
    else if (s == LIST) { draw_main(); draw_list(); }
    else if (s == STATES) draw_states();
    else if (s == NETS) draw_nets();
    else if (s == WRITE) draw_write();
    else if (s == UPDATE) draw_update();
    else if (s == ASSIGN) draw_assign();
    else { build(); draw_main(); }
    if (psx_doing()) {
        window(420, 120);
        middle(1, W / 2, H / 2 - 18, psx_doing() == DO_START ? T("Lädt ...", "Loading ...") : T("Einen Moment ...", "One moment ..."), TEXT);
    } else if (message[0]) {
        int w = width(0, message) + 48;
        if (w > W - 40) w = W - 40;
        box((W - w) / 2, H - 122, w, 48, 14, PICK, 256);
        print(0, (W - w) / 2 + 24, H - 110, message, DARK, w - 48);
    }
    if (mouse_there && mouse_seen) pointer();
}

/* also: has the emulator finished what it was asked for? */
int
menu_dirty(void)
{
    static int was;
    int d = psx_doing();
    static int upd_was;
    int upd = top() == UPDATE ? bm_upd_state() * 1000 + bm_upd_percent() : 0;
    if (upd != upd_was) { upd_was = upd; dirty = 1; }
    if (was && !d) {
        dirty = 1;
        if (was == DO_START) {
            if (psx_result()) { depth = -1; psx_pause(0); }
            else {
                go_area(A_GAMES);
                char b[190];
                snprintf(b, sizeof b, T("Das Spiel startet nicht: %.140s", "The game does not start: %.140s"), psx_error()[0] ? psx_error() : "?");
                say(b);
            }
        } else if (was == DO_RESET) close_menu();
        else if (was == DO_STOP) go_area(A_GAMES);
        else if (was == DO_LOAD) { if (psx_result()) { depth = -1; psx_pause(0); } else say(T("Der Spielstand ließ sich nicht laden.", "The state could not be loaded.")); }
        else if (was == DO_SAVE) { read_states(); say(psx_result() ? T("Gesichert.", "Saved.") : T("Nicht gesichert: Ist die Karte voll?", "Not saved: is the card full?")); }
        else if (was == DO_DISC) say(psx_result() ? T("CD gewechselt.", "Disc changed.") : T("Die CD ließ sich nicht wechseln.", "The disc could not be changed."));
    } else if (!was && d) dirty = 1;
    was = d;
    if (depth < 0 && !psx_running() && !d) open_menu();         /* without a game there is only the menu */
    if (depth >= 0 && !d && px_net_changed()) {                 /* games came over the network */
        char now[sizeof last_game] = "";
        if (area == A_GAMES && at >= 0 && at < ngames) snprintf(now, sizeof now, "%s", games[at].path);
        find_games();
        if (area == A_GAMES) {
            for (int i = 0; i < ngames; i++) if (!strcmp(games[i].path, now)) at = i;
            if (at >= ngames) at = ngames ? ngames - 1 : 0;
        }
        dirty = 1;
    }
    if (message[0] && px_micros() > message_until) { message[0] = 0; dirty = 1; }
    return dirty;
}
