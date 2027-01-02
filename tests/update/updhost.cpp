/* updhost.cpp -- from Pi4000: the real update.c on the PC with a card image.
 * upd_host IMAGE LIST.json PACKAGE.zip [what] ; what: check, update (default),
 * back, boot. LIMIT=n: the power goes before write number n+1. DROP=n: the
 * connection breaks every n bytes. Exit 0: DONE (or NEW for check).
 * SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/types.h>
#include <fatfs/ff.h>
#include <fatfs/diskio.h>
extern "C" {
#include "https.h"
#include "update.h"
#include "fat.h"
}
#include "../../core/menu.h"
px_options options;
PARTITION VolToPart[FF_VOLUMES] = { { 0, 2 } };
extern "C" {
/* the longest time the bar stands while installing, in thousandths of a second: a
   command 1 ms (a write 3), a sector 1/40 ms - about a slow card in a Pi */
static double still, still_max; static int still_at = -1, still_where;
static void bar_time(double t)
{
    int p = bm_upd_state() * 1000 + bm_upd_percent();
    static double all; static int ten = -1;
    all += t;
    if (getenv("BAR") && p / 10 != ten) { ten = p / 10; printf("%d: %d %% at %.1f s\n", p / 1000, p % 1000, all / 1000); }
    if (p != still_at) { still_at = p; still = 0; }
    still += t;
    if (bm_upd_state() == BM_UPD_INSTALL && still > still_max) { still_max = still; still_where = p % 1000; }
}
static int loud; static long writes, limit = -1; static FILE *img; int torn;
static long sw_a = -1, sw_b;                            /* writes before the first and after the last swap */
void kprintf(const char *f, ...) { if (!strcmp(f, "[UPDATE] %s\n")) { if (sw_a < 0) sw_a = writes - 8; sw_b = writes + 40; } if (!loud) return; va_list v; va_start(v, f); vprintf(f, v); va_end(v); }
int bm_sd_read(uint32_t l, uint32_t n, void *b) { bar_time(1 + n / 40.0); fseeko(img, (off_t)l * 512, SEEK_SET); return fread(b, 512, n, img) == n ? 0 : -1; }
int bm_sd_write(uint32_t l, uint32_t n, const void *b)
{
    bar_time(3 + n / 40.0);
    for (uint32_t i = 0; i < n; i++) {                    /* a long write may stop anywhere between its sectors */
        if (limit >= 0 && (n < 8 || (i & 63) == 0) && writes++ >= limit) { fflush(img); exit(99); }
        else if (limit < 0 && (n < 8 || (i & 63) == 0)) writes++;
        fseeko(img, (off_t)(l + i) * 512, SEEK_SET);
        if (fwrite((const char *)b + i * 512, 512, 1, img) != 1) return -1;
    }
    return 0;
}
DSTATUS disk_initialize(BYTE) { return 0; } DSTATUS disk_status(BYTE) { return 0; }
DRESULT disk_read(BYTE, BYTE *b, LBA_t s, UINT n) { return bm_sd_read(s, n, b) ? RES_ERROR : RES_OK; }
DRESULT disk_write(BYTE, const BYTE *b, LBA_t s, UINT n) { return bm_sd_write(s, n, b) ? RES_ERROR : RES_OK; }
DRESULT disk_ioctl(BYTE, BYTE c, void *p) { if (c == GET_SECTOR_COUNT) *(LBA_t *) p = 327680; if (c == GET_BLOCK_SIZE) *(DWORD *) p = 1; return RES_OK; }
void *ff_memalloc(UINT n) { return malloc(n); } void ff_memfree(void *p) { free(p); }
DWORD get_fattime(void) { return (2026u - 1980) << 25 | 12 << 21 | 19 << 16; }
int ff_mutex_create(int) { return 1; } void ff_mutex_delete(int) {} int ff_mutex_take(int) { return 1; } void ff_mutex_give(int) {}
int px_folder_mounts = 1; int bm_wlan_cfg_on(void) { return 1; } int px_in_use(const char *) { return 0; }
static uint32_t ms = 9000; uint32_t bm_wlan_ms(void) { return ms++; }
uint64_t bm_smb_unix_now(void) { return 1; } int bm_upd_online(void) { return !getenv("OFFLINE"); }
int bm_upd_drives_quiet(int f) { return !f; } void bm_upd_restart(void) {} void bm_upd_show(void) {} void bm_upd_say_restart(void) { kprintf("say restart\n"); }
/* the web: two files */
static const char *fn[2]; static FILE *web; static bm_https_sink snk; static void *sctx; static long since, drop; static int st, res; static long wsize;
int bm_https_start(const char *u, uint32_t from, uint64_t now, bm_https_sink s, void *c)
{
    (void)now; int z = strstr(u, "per_page") == 0;
    web = fopen(fn[z], "rb"); if (!web) return BM_HTTPS_E_NET;
    fseek(web, 0, SEEK_END); wsize = ftell(web); fseek(web, from, SEEK_SET);
    snk = s; sctx = c; since = 0; st = from ? 206 : 200; res = from != 0; if (!z) drop = 0; else if (getenv("DROP")) drop = atol(getenv("DROP"));
    if (from) kprintf("resumed at %u\n", from);
    return 0;
}
int bm_https_step(void)
{
    uint8_t b[16384]; size_t n = fread(b, 1, 1 + (size_t)rand() % sizeof b, web);
    if (!n) { fclose(web); web = 0; return BM_HTTPS_DONE; }
    since += (long)n;
    if (snk(sctx, b, (uint32_t)n)) return BM_HTTPS_E_SINK;
    if (drop && since > drop) { fclose(web); web = 0; return BM_HTTPS_E_NET; }
    return BM_HTTPS_BUSY;
}
void bm_https_stop(void) {} uint32_t bm_https_total(void) { return (uint32_t)wsize; } int bm_https_resumed(void) { return res; } int bm_https_status(void) { return st; }
}
static int locked;
void FilesLock(void) { if (locked++) { printf("LOCKED TWICE\n"); abort(); } }
void FilesUnlock(void) { locked--; }
int main(int c, char **v)
{
    const char *what = c > 4 ? v[4] : "update";
    loud = getenv("LOUD") != 0; if (getenv("LIMIT")) limit = atol(getenv("LIMIT"));
    img = fopen(v[1], "r+b"); fn[0] = v[2]; fn[1] = v[3];
    static FATFS fs; if (f_mount(&fs, "SD:", 1)) return 2;
    bm_upd_service();
    if (!strcmp(what, "boot")) { printf("previous %s\n", bm_upd_previous()); fflush(img); return 0; }
    if (!strcmp(what, "back")) bm_upd_ask_back();
    else {
        bm_upd_ask_check();
        while (bm_upd_state() == BM_UPD_CHECK) bm_upd_service();
        if (!strcmp(what, "check")) {
            printf("state %d error %d version %s settings %d\n", bm_upd_state(), bm_upd_error(), bm_upd_version(), bm_upd_settings_lost());
            const char *l; for (int i = 0; (l = bm_upd_line(i)); i++) printf("%s\n", l);
            return bm_upd_state() == BM_UPD_NEW ? 0 : 1;
        }
        if (bm_upd_state() != BM_UPD_NEW) { printf("state %d error %d\n", bm_upd_state(), bm_upd_error()); return 1; }
        bm_upd_ask_start();
    }
    int last = -1;
    while (bm_upd_busy() && bm_upd_state() != BM_UPD_DONE) {
        bm_upd_service();
        int p = bm_upd_state() * 1000 + bm_upd_percent();
        if (p < last && bm_upd_busy()) printf("bar went back: %d %d\n", last, p);
        last = p;
    }
    fflush(img);
    printf("state %d error %d version %s previous %s writes %ld settings %d swap %ld %ld\n", bm_upd_state(), bm_upd_error(), bm_upd_version(), bm_upd_previous(), writes, bm_upd_settings_lost(), sw_a, sw_b);
    printf("bar stood %.0f ms at %d %%\n", still_max, still_where);
    return bm_upd_state() == BM_UPD_DONE ? 0 : 1;
}
