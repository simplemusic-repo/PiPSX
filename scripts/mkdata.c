/*
 * mkdata.c -- makes the data partition (the second one, exFAT, "PIPSX") inside
 * an image and copies a folder onto it. It uses the FatFs of Circle, the same
 * code that reads the partition on the Pi. scripts/make-image.sh builds it.
 *     mkdata image folder
 */
#define _FILE_OFFSET_BITS 64
#define DIR HOSTDIR                     /* ff.h has a DIR of its own */
#include <dirent.h>
#undef DIR
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "ff.h"
#include "diskio.h"

PARTITION VolToPart[FF_VOLUMES] = { { 0, 2 }, { 0, 1 }, { 2, 0 }, { 3, 0 }, { 4, 0 }, { 5, 0 }, { 6, 0 } };
static FILE *img;

DSTATUS disk_initialize(BYTE d) { return d ? STA_NOINIT : 0; }
DSTATUS disk_status(BYTE d)     { return d ? STA_NOINIT : 0; }
DRESULT disk_read(BYTE d, BYTE *b, LBA_t s, UINT n)        { (void) d; return fseeko(img, (off_t) s * 512, SEEK_SET) || fread(b, 512, n, img) != n ? RES_ERROR : RES_OK; }
DRESULT disk_write(BYTE d, const BYTE *b, LBA_t s, UINT n) { (void) d; return fseeko(img, (off_t) s * 512, SEEK_SET) || fwrite(b, 512, n, img) != n ? RES_ERROR : RES_OK; }
DRESULT disk_ioctl(BYTE d, BYTE c, void *v)
{
    (void) d;
    if (c == GET_SECTOR_COUNT) { fseeko(img, 0, SEEK_END); *(LBA_t *) v = ftello(img) / 512; }
    if (c == GET_SECTOR_SIZE)  *(WORD *) v = 512;
    if (c == GET_BLOCK_SIZE)   *(DWORD *) v = 8192;
    return RES_OK;
}
DWORD get_fattime(void)
{
    time_t t = time(NULL);
    struct tm *m = localtime(&t);
    return (DWORD) (m->tm_year - 80) << 25 | (m->tm_mon + 1) << 21 | m->tm_mday << 16 | m->tm_hour << 11 | m->tm_min << 5 | m->tm_sec / 2;
}
void *ff_memalloc(UINT n) { return malloc(n); }
void  ff_memfree(void *p) { free(p); }

static void ok(FRESULT r, const char *what) { if (r != FR_OK) { fprintf(stderr, "mkdata: %s: error %d\n", what, r); exit(1); } }

static void tree(const char *from, const char *to)
{
    static char buf[1 << 20];
    HOSTDIR *d = opendir(from);
    struct dirent *e;
    if (!d) { perror(from); exit(1); }
    while ((e = readdir(d))) {
        char a[1000], b[1000];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(a, sizeof a, "%s/%s", from, e->d_name);
        snprintf(b, sizeof b, "%s/%s", to, e->d_name);
        if (stat(a, &st)) { perror(a); exit(1); }
        if (S_ISDIR(st.st_mode)) { ok(f_mkdir(b), b); tree(a, b); continue; }
        FILE *in = fopen(a, "rb");
        FIL   out;
        UINT  n, w;
        if (!in) { perror(a); exit(1); }
        ok(f_open(&out, b, FA_WRITE | FA_CREATE_NEW), b);
        while ((n = fread(buf, 1, sizeof buf, in))) { ok(f_write(&out, buf, n, &w), b); if (w != n) ok(FR_DENIED, "full"); }
        ok(f_close(&out), b);
        fclose(in);
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    static BYTE  work[1 << 18];
    static FATFS fs;
    static const MKFS_PARM parm = { FM_EXFAT, 0, 0, 0, 32768 };
    if (argc != 3 || !(img = fopen(argv[1], "r+b"))) { fprintf(stderr, "mkdata image folder\n"); return 1; }
    ok(f_mkfs("SD:", &parm, work, sizeof work), "format");
    ok(f_mount(&fs, "SD:", 1), "mount");
    ok(f_setlabel("SD:PIPSX"), "label");
    tree(argv[2], "SD:");
    ok(f_mount(0, "SD:", 0), "unmount");
    return fclose(img) ? 1 : 0;
}
