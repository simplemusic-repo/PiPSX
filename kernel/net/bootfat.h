/* bootfat.h -- from Pi4000: the drive PIPSXBOOT while the kernel runs
 * (bootfat.c), the functions of fat.h with bfat_ for bm_fat_.
 * SPDX-License-Identifier: MIT */
#ifndef BM_FAT_BOOT_H
#define BM_FAT_BOOT_H
#include "fat.h"
int bfat_mount(int nth);
int bfat_find(const char *path, bm_file_t *out);
int bfat_list(const char *dir, int (*cb)(const bm_file_t *f, void *ctx), void *ctx);
int bfat_read_at(const bm_file_t *f, uint64_t off, void *buf, uint32_t len);
int bfat_rewrite(bm_file_t *f, const void *data, uint32_t len);
int bfat_create(const char *dir, const char *name, int is_dir, bm_file_t *out);
int bfat_write_at(bm_file_t *f, uint64_t off, const void *data, uint32_t len);
int bfat_delete(const char *path);
int bfat_rename(const char *from, const char *todir, const char *name);
int bfat_space(uint64_t *total, uint64_t *free);
/* a new, empty file gets its whole size at once, in one piece, and is then
   written with bfat_fill (off a multiple of 512; what is behind the data in its
   last sector may be anything). BM_FAT_E_FULL: no free piece that long - then
   the usual way. A file made bit by bit costs two writes to the FAT for every
   2 KB: tens of thousands for the kernels, and minutes on a slow card. */
int bfat_reserve(bm_file_t *f, uint32_t size);
int bfat_fill(const bm_file_t *f, uint32_t off, const void *data, uint32_t len);
/* two files change their contents. `live` has the one or the other at every
   moment, also when the power goes away in between: one sector decides */
int bfat_swap(const char *live, const char *other);
/* do both names, two files or two folders, lead to the very same clusters? That
   is what is left when the power goes in the middle of a swap or a rename */
int bfat_twins(const char *a, const char *b);
/* the name goes, its clusters stay taken: they belong to another file */
int bfat_forget(const char *path);
#endif
