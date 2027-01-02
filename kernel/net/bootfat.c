/* bootfat.c -- from Pi4000: a FAT32 of its own for the drive PIPSXBOOT, for the
 * update (update.c). FatFs cannot let two files change their contents with one
 * sector, and that is what keeps the Pi starting when the power goes. FatFs has
 * this drive mounted only for a moment at the start and for hdmi.txt; the
 * sectors go the same way as its own (updkern.cpp).
 *
 * SPDX-License-Identifier: MIT
 */
#define bm_fat_mount        bfat_mount
#define bm_fat_is_exfat     bfat_is_exfat
#define bm_fat_find         bfat_find
#define bm_fat_list         bfat_list
#define bm_fat_list_all     bfat_list_all
#define bm_fat_list_dir     bfat_list_dir
#define bm_fat_read         bfat_read
#define bm_fat_rewrite      bfat_rewrite
#define bm_fat_runs         bfat_runs
#define bm_fat_invalidate   bfat_invalidate
#define bm_fat_create       bfat_create
#define bm_fat_write_at     bfat_write_at
#define bm_fat_read_at      bfat_read_at
#define bm_fat_truncate     bfat_truncate
#define bm_fat_alloc_run    bfat_alloc_run
#define bm_fat_delete       bfat_delete
#define bm_fat_mend         bfat_mend
#define bm_fat_rename       bfat_rename
#define bm_fat_space        bfat_space
#define bm_fat_label        bfat_label
#include "bootfat_core.h"
#include "bootfat.h"

static int two(const char *a, const char *b, bm_file_t *x, bm_file_t *y)
{
    if (!f_ok || f_exfat) return BM_FAT_E_TYPE;
    if (fat_find_nl(a, x) || fat_find_nl(b, y)) return BM_FAT_E_NOTFOUND;
    return x->is_dir != y->is_dir ? BM_FAT_E_TYPE : 0;
}
#define FB 32u                                            /* FAT sectors at a time */
static uint8_t fb[FB * 512u] __attribute__((aligned(8)));
static int reserve(bm_file_t *f, uint32_t size)
{
    if (!f_ok || f_exfat || f->is_dir || f->clus >= 2 || !size) return BM_FAT_E_TYPE;
    int e = entry_now(f);
    if (e) return e;
    if (flush()) return BM_FAT_E_IO;
    const uint32_t need = nclus_of(size);
    uint32_t run = 0, first = 0;
    for (uint32_t s = 0; s < f_fatsz && run < need; s += FB) {      /* free clusters in a row */
        uint32_t n = f_fatsz - s < FB ? f_fatsz - s : FB;
        if (bm_sd_read(f_fat + s, n, fb)) return BM_FAT_E_IO;
        for (uint32_t i = 0; i < n * 128u && run < need; i++) {
            uint32_t c = s * 128u + i;
            if (c < 2 || c >= f_nclus || (le32(fb + i * 4) & 0x0fffffffu)) { run = 0; continue; }
            if (!run++) first = c;
        }
    }
    if (run < need) return BM_FAT_E_FULL;
    for (uint32_t c = first; c < first + need; ) {                  /* chain them, in every copy of the FAT */
        uint32_t s = c / 128u, n = (first + need - 1) / 128u - s + 1;
        if (n > FB) n = FB;
        if (bm_sd_read(f_fat + s, n, fb)) return BM_FAT_E_IO;
        for (; c < first + need && c < (s + n) * 128u; c++) {
            uint8_t *p = fb + (c - s * 128u) * 4;
            put32(p, (le32(p) & 0xf0000000u) | (c + 1 < first + need ? c + 1 : 0x0fffffffu));
        }
        for (uint32_t k = 0; k < f_nfats; k++) if (bm_sd_write(f_fat + k * f_fatsz + s, n, fb)) return BM_FAT_E_IO;
    }
    sec_lba = 0xffffffffu;                                          /* it may be one of those sectors */
    pos_drop();
    if (f_free >= 0) f_free = f_free > (int64_t)need ? f_free - need : 0;
    f->clus = first; f->size = size; f->contig = 0;
    if (set_entry(f)) return BM_FAT_E_IO;
    fsinfo_unknown();
    return flush() ? BM_FAT_E_IO : 0;
}
int bfat_reserve(bm_file_t *f, uint32_t size) { fat_lock(); int r = reserve(f, size); fat_unlock(); return r; }
int bfat_fill(const bm_file_t *f, uint32_t off, const void *data, uint32_t len)
{
    if (!f_ok || f->clus < 2 || (off & 511u) || off + len > f->size) return BM_FAT_E_TYPE;
    fat_lock();
    int r = flush() ? BM_FAT_E_IO : 0;
    uint32_t lba = clus_lba(f->clus) + off / 512u, n = (len + 511u) / 512u;
    if (sec_lba >= lba && sec_lba < lba + n) sec_lba = 0xffffffffu;
    if (!r && bm_sd_write(lba, n, data)) r = BM_FAT_E_IO;
    fat_unlock();
    return r;
}
int bfat_swap(const char *live, const char *other)
{
    bm_file_t a, b;
    fat_lock();
    int r = two(live, other, &a, &b);
    if (!r && a.is_dir) r = BM_FAT_E_TYPE;
    if (!r && flush()) r = BM_FAT_E_IO;
    if (!r) {
        uint32_t ac = a.clus; uint64_t as = a.size;
        a.clus = b.clus; a.size = b.size;
        b.clus = ac;     b.size = as;
        pos_drop();
        if (set_entry(&a) || flush() || set_entry(&b) || flush()) r = BM_FAT_E_IO;
    }
    fat_unlock();
    return r;
}
int bfat_twins(const char *a, const char *b)
{
    bm_file_t x, y;
    fat_lock();
    int r = two(a, b, &x, &y) == 0 && x.clus >= 2 && x.clus == y.clus;
    fat_unlock();
    return r;
}
int bfat_forget(const char *path)
{
    bm_file_t f;
    fat_lock();
    int r = !f_ok ? BM_FAT_E_IO : fat_find_nl(path, &f) ? BM_FAT_E_NOTFOUND : !f.dirent_lba ? BM_FAT_E_TYPE : mark_deleted(&f);
    if (flush() && !r) r = BM_FAT_E_IO;
    pos_drop();
    fat_unlock();
    return r;
}
