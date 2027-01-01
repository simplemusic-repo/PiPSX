/*
 * psx.c -- runs PCSX-ReARMed: its libretro interface on one side, the kernel of
 * the Pi and the menu on the other. Everything here that is not said otherwise
 * runs on core 1.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "libretro.h"
#include "pipsx.h"
#include "fine.h"
#include "menu.h"
#include "psx.h"

#define T(de, en) (options.language ? (en) : (de))
volatile struct psx_input psx_input[2];
int px_folder_mounts;                       /* the network asks for it; no folders are disks here */

/* ---------------- requests of the menu ---------------- */

static volatile int doing, result, paused, running, changed;
static int  arg_n;
static char arg_path[300], game_path[300], title[128];
static char error[200];

void
psx_do(int what, int n, const char *path)       /* core 0 */
{
    if (doing) return;
    arg_n = n;
    if (path) snprintf(arg_path, sizeof arg_path, "%s", path);
    error[0] = 0;
    __atomic_store_n(&doing, what, __ATOMIC_RELEASE);
    px_wake();
}
int         psx_doing(void)       { return doing; }
int         psx_result(void)      { return result; }
void        psx_pause(int on)     { paused = on; px_wake(); }
int         psx_running(void)     { return running; }
const char *psx_title(void)       { return title; }
const char *psx_error(void)       { return error; }

/* for the network: 1: this file is being played */
int
px_in_use(const char *path)
{
    const char *root = px_root();
    size_t      n = strlen(root);
    return running && !strncmp(game_path, root, n) && !strcasecmp(game_path + n + (game_path[n] == '/'), path);
}

/* ---------------- options of the emulator ---------------- */

static const char *
option(const char *k)
{
#define IS(s) !strcmp(k, "pcsx_rearmed_" s)
#define ON(v) ((v) ? "enabled" : "disabled")
    if (IS("rgb32_output"))            return "enabled";
    if (IS("scale_hires"))             return "disabled";
    if (IS("drc_thread"))              return "enabled";
    if (IS("gpu_thread_rendering"))    return "enabled";
    if (IS("spu_thread"))              return "enabled";
    if (IS("cd_readahead"))            return "75";
    if (IS("neon_enhancement_enable")) return "disabled";       /* fine.c does it better */
    if (IS("dithering"))               return ON(options.dither);
    if (IS("frameskip_type"))          return options.skip ? "auto" : "disabled";
    if (IS("psxclock"))                return options.clock == 1 ? "75" : options.clock == 2 ? "100" : "auto";
    if (IS("spu_interpolation"))       return options.smooth == 0 ? "off" : options.smooth == 1 ? "simple" : "gaussian";
    if (IS("spu_reverb"))              return ON(options.reverb);
    if (IS("bios"))                    return options.hle ? "HLE" : "auto";
    if (IS("show_bios_bootlogo"))      return ON(options.bootlogo);
    if (IS("memcard1"))                return options.sharedcard ? "shared" : "serial";
    if (IS("memcard2"))                return "shared";
    if (IS("vibration"))               return "disabled";
    return NULL;
}

/* the others as the emulator suggests them */
#define DEFAULTS 120
static struct { const char *key, *value; } suggested[DEFAULTS];
static int nsuggested;

static void
suggest(const struct retro_core_option_v2_definition *d)
{
    nsuggested = 0;
    for (; d && d->key && nsuggested < DEFAULTS; d++) {
        suggested[nsuggested].key     = d->key;
        suggested[nsuggested++].value = d->default_value ? d->default_value : d->values[0].value;
    }
}

/* ---------------- what the emulator asks for ---------------- */

static double   fps = 60;
static retro_audio_buffer_status_callback_t audio_status;
static struct retro_disk_control_ext_callback disc;
static int      has_disc;
extern int      cdr_quick;                  /* cdrom.c: short ways for the laser */
static void    *sound;

static void
log_line(enum retro_log_level level, const char *fmt, ...)
{
    char    b[400];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (n >= (int) sizeof b) n = sizeof b - 1;
    while (n > 0 && b[n - 1] == '\n') b[--n] = 0;
    if (level >= RETRO_LOG_ERROR) snprintf(error, sizeof error, "%.190s", b);
    if (n && level > RETRO_LOG_DEBUG) px_log("%s", b);
}

static bool
environment(unsigned cmd, void *data)
{
    static char dir_bios[64], dir_saves[64];
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *) data)->log = log_line;
            return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            *(bool *) data = true;
            return true;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            snprintf(dir_bios, sizeof dir_bios, "%s/bios", px_root());
            *(const char **) data = dir_bios;
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            snprintf(dir_saves, sizeof dir_saves, "%s/saves", px_root());
            *(const char **) data = dir_saves;
            return true;
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            *(unsigned *) data = 2;
            return true;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
            suggest(((const struct retro_core_options_v2 *) data)->definitions);
            return true;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
            suggest(((const struct retro_core_options_v2_intl *) data)->us->definitions);
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            struct retro_variable *v = data;
            v->value = option(v->key);
            for (int i = 0; !v->value && i < nsuggested; i++)
                if (!strcmp(suggested[i].key, v->key)) v->value = suggested[i].value;
            return v->value != NULL;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool *) data = changed;
            changed = 0;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return *(const enum retro_pixel_format *) data == RETRO_PIXEL_FORMAT_XRGB8888;
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
            fps = ((const struct retro_system_av_info *) data)->timing.fps;
            return true;
        case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
            audio_status = data ? ((const struct retro_audio_buffer_status_callback *) data)->callback : NULL;
            return true;
        case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
            *(unsigned *) data = 1;
            return true;
        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
            disc     = *(const struct retro_disk_control_ext_callback *) data;
            has_disc = 1;
            return true;
        case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        case RETRO_ENVIRONMENT_SET_GEOMETRY:
        case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
        case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
            return true;
        case RETRO_ENVIRONMENT_SET_MESSAGE:
            px_log("message: %s", ((const struct retro_message *) data)->msg);
            return true;
        default:
            return false;
    }
}

int psx_discs(void) { return running && has_disc ? (int) disc.get_num_images() : 0; }
int psx_disc(void)  { return running && has_disc ? (int) disc.get_image_index() : 0; }

static unsigned pictures;
unsigned px_lines;                          /* of the console, in the next picture */

/* ---------------- the improved picture ---------------- */

static int lowered;                         /* the resolution is too much for this game: so many steps less */

/* For the log: did the whole picture turn black from one to the next? Then it came from
   here; if the monitor does it alone, nothing is said. A look at some points is enough. */
static void
look(const uint32_t *p, unsigned pitch, unsigned w, unsigned h, const char *who)
{
    static unsigned bright, black, told;
    unsigned sum = 0, n = 0;
    for (unsigned y = h / 32; y < h; y += h / 16 + 1)
        for (unsigned x = w / 64; x < w; x += w / 32 + 1, n++) sum += p[(size_t) y * pitch + x] >> 8 & 255;
    sum = n ? sum / n : 0;
    if (sum < 2) {
        if (!black && bright > 16 && told < 60) { told++; px_log("the picture turned black (%s, %ux%u, before %u)", who, w, h, bright); }
        black++;
    } else {
        if (black && bright > 16 && told < 60 && black < 100) px_log("the picture is back after %u black ones", black);
        black = 0;
        bright = sum;
    }
}

void fine_picture(const uint32_t *p, unsigned pitch, unsigned w, unsigned h) { look(p, pitch, w, h, "improved"); px_lines = fine_lines; px_picture(p, pitch, w, h); }
void fine_wait(void) { px_wait(); }
void fine_go(void)   { px_go(); }
void fine_wake(void) { px_wake(); }
void fine_turn(void) { px_yield(); px_go(); }
/* core 1 helps while the PlayStation waits for the time to go by */
int fine_helper(void (*f)(void *)) { px_thread(f, NULL, 3, "painter"); px_thread(f, NULL, 1, "painter"); return 2; }

static void
improve(void)
{
    fine_config c = { options.res + 1 - lowered, options.steady, options.texture, options.colors, options.dither };
    if (c.scale < 1) c.scale = 1;
    if (!options.res && !options.steady && !options.texture && !options.colors) c.scale = 0;
    fine_setup(&c, fine_idle());
}

/* for the log: how many of 100 polygons had their exact corners, and from where */
const char *
psx_corners(void)
{
    static char text[240];
    static unsigned before[4];
    unsigned d[4], all = 0;
    for (int i = 0; i < 4; i++) { d[i] = fine_count[i] - before[i]; before[i] += d[i]; all += d[i]; }
    if (!all || !fine_on) return "";
    snprintf(text, sizeof text, ", corners %u: %u followed, %u partly, %u by place, %u unknown", all,
             (unsigned) (d[0] * 100ull / all), (unsigned) (d[1] * 100ull / all), (unsigned) (d[2] * 100ull / all), (unsigned) (d[3] * 100ull / all));
    if (fine_odd.n) {                       /* an example, to find out why */
        size_t l = strlen(text);
        l += snprintf(text + l, sizeof text - l, ", such as %02x", fine_odd.cmd);
        for (int i = 0; i < fine_odd.n; i++)
            l += snprintf(text + l, sizeof text - l, " %d,%d:%d", (int) (fine_odd.xy[i] << 21) >> 21, (int) (fine_odd.xy[i] << 5) >> 21, (int) fine_odd.z[i]);
        fine_odd.n = 0;
    }
    return text;
}

/* once a second: are its cores too slow? */
static void
relieve(int percent)
{
    static int slow, full;
    int busy = px_busy(2), on = fine_on && options.res - lowered > 0;
    slow = on && percent < 96 && busy > 60 ? slow + 1 : 0;
    full = on && busy > 96 ? full + 1 : 0;              /* still in time: that may last a little */
    if ((slow < 3 && full < 10) || FilesLoading()) return;      /* that is over soon */
    px_log("speed %d %%, cores %d %d %d %%, for %d and %d s", percent, px_busy(1), busy, px_busy(3), slow, full);
    slow = full = 0;
    lowered++;
    px_log("the picture is too much work: now %d times the resolution", options.res + 1 - lowered);
    improve();
}
static uint32_t *last;                      /* a copy of the last picture, for the thumbnails */
static unsigned last_w, last_h;

static void
video(const void *data, unsigned w, unsigned h, size_t pitch)
{
    if (!data || data == RETRO_HW_FRAME_BUFFER_VALID || !w || !h || w > 1024 || h > 512) return;
    if (fine_shown) fine_shown = 0;         /* the improved one is there already */
    else { look(data, pitch / 4, w, h, "original"); px_lines = h; px_picture(data, pitch / 4, w, h); }
    if (!last) last = malloc(1024 * 512 * 4);
    last_w = w;
    last_h = h;
    if (last && pictures % 8 == 0)          /* now and then is enough */
        for (unsigned y = 0; y < h; y++) memcpy(last + y * w, (const char *) data + y * pitch, w * 4);
    pictures++;
}

static void   sample(int16_t l, int16_t r)                  { (void) l; (void) r; }
static size_t samples(const int16_t *d, size_t n)           { px_audio(sound, d, (int) n, 0); return n; }
static void   poll(void)                                    { }

static int16_t
input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (port > 1) return 0;
    if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD) {
        uint32_t b = psx_input[port].bits;
        return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t) b : b >> id & 1;
    }
    if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_MOUSE) {
        if (!psx_input[port].mouse) return 0;
        if (id == RETRO_DEVICE_ID_MOUSE_LEFT) return psx_mouse.buttons & 1;
        if (id == RETRO_DEVICE_ID_MOUSE_RIGHT) return psx_mouse.buttons >> 1 & 1;
        if (id != RETRO_DEVICE_ID_MOUSE_X && id != RETRO_DEVICE_ID_MOUSE_Y) return 0;
        /* a report holds 127 at the most; what is left comes with the next ones */
        volatile int *from = id == RETRO_DEVICE_ID_MOUSE_X ? &psx_mouse.dx : &psx_mouse.dy;
        int v = __atomic_load_n(from, __ATOMIC_RELAXED);
        if (v > 500 || v < -500) __atomic_store_n(from, v = v > 0 ? 500 : -500, __ATOMIC_RELAXED);
        v = v > 127 ? 127 : v < -127 ? -127 : v;
        __atomic_fetch_sub(from, v, __ATOMIC_RELAXED);
        return v;
    }
    if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_ANALOG) {
        if (index == RETRO_DEVICE_INDEX_ANALOG_LEFT) return id ? psx_input[port].ly : psx_input[port].lx;
        if (index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) return id ? psx_input[port].ry : psx_input[port].rx;
    }
    return 0;
}

/* ---------------- games ---------------- */

static void
controllers(void)
{
    for (int i = 0; i < 2; i++)
        retro_set_controller_port_device(i, psx_input[i].mouse ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0) : i == 1 && !psx_input[1].there ? RETRO_DEVICE_NONE
            : options.padtype[i] == PADTYPE_DIGITAL ? RETRO_DEVICE_JOYPAD : RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1));
}

static void
stop(void)
{
    if (!running) return;
    running = 0;
    fine_idle();
    fine_setup(&(fine_config) { 0 }, NULL);
    retro_unload_game();
    retro_deinit();
    audio_status = NULL;
    has_disc     = 0;
    last_w = last_h = 0;
    px_log("game ended");
}

static int
start(const char *path)
{
    static int once;
    struct retro_game_info g = { path, NULL, 0, NULL };
    struct retro_system_av_info av;

    stop();
    px_log("start %s", path);
    snprintf(game_path, sizeof game_path, "%s", path);
    const char *s = strrchr(path, '/');
    snprintf(title, sizeof title, "%.120s", s ? s + 1 : path);
    char *dot = strrchr(title, '.');
    if (dot && dot != title) *dot = 0;
    if (!once) {
        once = 1;
        retro_set_environment(environment);
        retro_set_video_refresh(video);
        retro_set_audio_sample(sample);
        retro_set_audio_sample_batch(samples);
        retro_set_input_poll(poll);
        retro_set_input_state(input);
        sound = px_audio_open(44100);
    }
    changed = 0;
    cdr_quick = !options.slowcd;
    retro_init();
    if (!retro_load_game(&g)) {
        retro_deinit();
        px_log("the game does not start: %s", error);
        return 0;
    }
    retro_get_system_av_info(&av);
    fps      = av.timing.fps;
    pictures = 0;
    running  = 1;
    controllers();
    lowered = 0;
    improve();
    { char b[700]; options_text(b, sizeof b); px_log("options: %s", b); }
    return 1;
}

/* ---------------- saved states ---------------- */

struct state_head {
    char     magic[8];              /* "PIPSX 1" */
    uint32_t size, when;
    uint16_t thumb[THUMB_W * THUMB_H];
};
#define MAGIC "PIPSX 1"

static void
state_path(int slot, char *p, size_t n)
{
    snprintf(p, n, "%s/states/%s.%d", px_root(), title, slot);
}

static void
thumbnail(uint16_t *t)
{
    for (int y = 0; y < THUMB_H; y++)
        for (int x = 0; x < THUMB_W; x++) {
            uint32_t c = last && last_w && last_h ? last[(y * last_h / THUMB_H) * last_w + x * last_w / THUMB_W] : 0;
            *t++ = (c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F);
        }
}

/* first under another name: when the power goes off, the old one is still there */
static int
state_save(int slot)
{
    char   p[400], tmp[410];
    size_t n  = retro_serialize_size();
    struct state_head *h = malloc(sizeof *h + n);
    int    ok = 0;
    if (!h) return 0;
    memcpy(h->magic, MAGIC, 8);
    h->size = n;
    h->when = px_unix();
    thumbnail(h->thumb);
    if (retro_serialize(h + 1, n)) {
        state_path(slot, p, sizeof p);
        snprintf(tmp, sizeof tmp, "%s.tmp", p);
        int fd = px_open(tmp, 1, 1, 1);
        if (fd >= 0) {
            long want = sizeof *h + n;
            ok = px_write(fd, h, want) == want;
            if (px_close(fd) != 0) ok = 0;
            if (ok) ok = px_rename(tmp, p);
            else px_unlink(tmp);
        }
    }
    free(h);
    px_log("state %d %s", slot, ok ? "saved" : "NOT saved");
    return ok;
}

static int
state_load(int slot)
{
    char   p[400];
    size_t n  = retro_serialize_size();
    struct state_head *h = malloc(sizeof *h + n);
    int    ok = 0;
    if (!h) return 0;
    state_path(slot, p, sizeof p);
    int fd = px_open(p, 0, 0, 0);
    if (fd >= 0) {
        long want = sizeof *h + n;
        ok = px_read(fd, h, want) == want && !memcmp(h->magic, MAGIC, 8) && h->size == n;
        px_close(fd);
        if (ok) ok = retro_unserialize(h + 1, n);
    }
    free(h);
    px_log("state %d %s", slot, ok ? "loaded" : "NOT loaded");
    return ok;
}

int
state_thumb(int slot, uint16_t *rgb565, uint32_t *when)      /* core 0 */
{
    static struct state_head h;
    char p[400];
    state_path(slot, p, sizeof p);
    int fd = px_open(p, 0, 0, 0);
    if (fd < 0) return 0;
    int ok = px_read(fd, &h, sizeof h) == (long) sizeof h && !memcmp(h.magic, MAGIC, 8);
    px_close(fd);
    if (!ok) return 0;
    memcpy(rgb565, h.thumb, sizeof h.thumb);
    *when = h.when;
    return 1;
}

/* ---------------- the time ---------------- */

static volatile int speed = -1, shown;
static volatile unsigned longest;

int psx_speed(void) { return running ? speed : -1; }
int psx_fps(void)   { return shown; }
int psx_rate(void)  { return running ? (int) (fps * 1000 + 0.5) : 0; }

unsigned psx_longest(void) { unsigned t = longest; longest = 0; return t; }

/* The game stands still although the console runs at full speed: it waits for something,
   mostly the disc. frames: of the console, since its last picture. */
extern unsigned cdr_commands;
extern unsigned char cdr_last[8];
static volatile unsigned pause_most, pause_count, low_fps = 999;

static void
stood_still(unsigned frames, unsigned commands)
{
    static int told;
    unsigned ms = (unsigned) (frames * 1000 / fps);
    if (ms > pause_most) pause_most = ms;
    if (ms < 120) return;
    pause_count++;
    if (told >= 80 || ms > 2000) return;
    told++;
    char b[60];
    int  n = 0, k = commands > 8 ? 8 : (int) commands;
    b[0] = 0;
    for (int i = k; i > 0; i--) n += snprintf(b + n, sizeof b - n, " %02x", cdr_last[(cdr_commands - i) & 7]);
    px_log("the game stood still for %u ms, %u disc commands:%s", ms, commands, b);
}

const char *
psx_pauses(void)
{
    static char b[100];
    snprintf(b, sizeof b, "game: %u fps at least, longest pause %u ms, %u over 120 ms", low_fps == 999 ? 0 : low_fps, pause_most, pause_count);
    pause_most = pause_count = 0;
    low_fps = 999;
    return b;
}

static void
request(void)
{
    int ok = 1;
    switch (doing) {
        case DO_START:   ok = start(arg_path); break;
        case DO_STOP:    stop(); break;
        case DO_RESET:   if (running) retro_reset(); break;
        case DO_SAVE:    ok = running && state_save(arg_n); break;
        case DO_LOAD:    ok = running && state_load(arg_n); break;
        case DO_OPTIONS: changed = 1; lowered = 0; cdr_quick = !options.slowcd; if (running) { controllers(); improve(); char b[700]; options_text(b, sizeof b); px_log("options: %s", b); } break;
        case DO_DISC:
            ok = running && has_disc && disc.set_eject_state(true) && disc.set_image_index(arg_n);
            /* the game has to see the lid open for a while */
            for (int i = 0; running && i < 60; i++) retro_run();
            if (running && has_disc) disc.set_eject_state(false);
            break;
    }
    result = ok;
    __atomic_store_n(&doing, DO_NOTHING, __ATOMIC_RELEASE);
}

void
psx_main(void *unused)
{
    uint64_t next = px_micros(), second = next;
    unsigned frames = 0, pics = 0;
    int      there = 0;

    (void) unused;
    for (;;) {
        if (doing) { request(); next = second = px_micros(); frames = 0; pics = pictures; }
        if (!running || paused) {
            px_sleep_ms(2);
            next = second = px_micros();
            frames = 0;
            pics = pictures;
            continue;
        }
        int plugged = psx_input[1].there | psx_input[0].mouse << 1 | psx_input[1].mouse << 2;
        if (plugged != there) { there = plugged; controllers(); }
        if (audio_status) {
            /* Pictures are left out only when it really is too slow. How much sound is waiting
               says nothing: it is fetched in larger pieces, and after the menu it is empty. */
            static int behind;                  /* a single delay is caught up again: only if it lasts */
            behind = px_micros() > next + 30000 ? behind + 1 : 0;
            int late = behind > 10;
            audio_status(true, late ? 0 : 100, late);
        }
        fine_frame();
        uint64_t begin = px_micros();
        retro_run();
        begin = px_micros() - begin;
        if (begin > longest) longest = begin;
        static unsigned still, seen_pics, seen_commands;
        still++;
        if (pictures != seen_pics) {
            stood_still(still, cdr_commands - seen_commands);
            seen_pics = pictures; seen_commands = cdr_commands; still = 0;
        }
        frames++;

        /* the time of the console goes by as the real one does */
        next += (uint64_t) (1000000 / fps);
        uint64_t now = px_micros();
        if (now > next + 100000) next = now;            /* far behind: no hurry afterwards */
        while (px_micros() < next) px_wait();
        px_go();
        if (now - second >= 1000000) {
            speed  = (int) (frames * 100000000.0 / fps / (double) (now - second) + 0.5);
            shown  = (int) ((pictures - pics) * 1000000ull / (now - second));
            if (shown < (int) low_fps) low_fps = shown;
            relieve(speed);
            second = now;
            frames = 0;
            pics   = pictures;
        }
    }
}
