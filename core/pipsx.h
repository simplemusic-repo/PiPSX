/* pipsx.h -- between the emulator core with its menu (C) and the kernel of the Pi */
#ifndef PIPSX_H
#define PIPSX_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* the kernel gives */
const char *px_root(void);                          /* data partition, without "/" at the end */
uint64_t    px_micros(void);
void        px_sleep_ms(unsigned ms);
void        px_message(int fatal, const char *title, const char *text);
void        px_log(const char *fmt, ...);
void       *px_audio_open(int rate);
void        px_audio_close(void *src);
void        px_audio(void *src, const void *buf, int frames, int gain);
int         px_audio_fill(void *src);               /* frames that wait to be played */
/* a finished picture, 0xXXRRGGBB; is copied before it returns */
extern unsigned px_lines;                           /* lines of the console in the next one */
void        px_picture(const uint32_t *pixels, unsigned pitch, unsigned w, unsigned h);

/* memory, files and threads for the C library of the core (glue.c) */
void       *px_malloc(size_t size);
void        px_mfree(void *ptr);
void        px_yield(void);
int         px_open(const char *path, int write, int create, int trunc);     /* -1: no */
int         px_close(int fd);
long        px_read(int fd, void *buf, size_t n);
long        px_write(int fd, const void *buf, size_t n);
int64_t     px_seek(int fd, int64_t pos);           /* new position, -1: error */
int64_t     px_size(int fd);
int         px_truncate(int fd, int64_t size);
int         px_sync(int fd);
int         px_stat(const char *path, int64_t *size, int *is_dir, uint32_t *time);
int         px_mkdir(const char *path);
int         px_unlink(const char *path);
int         px_rename(const char *from, const char *to);
void       *px_opendir(const char *path);
int         px_readdir(void *dir, char *name, size_t max, int *is_dir);      /* 0: end */
void        px_closedir(void *dir);
uint32_t    px_unix(void);                          /* local time in seconds, 0: not known */

/* threads: core 1 is the PlayStation, core 2 draws, core 3 has sound, disc and compiler */
void       *px_thread(void (*fn)(void *), void *arg, unsigned core, const char *name);
void        px_thread_join(void *t);
void        px_wake(void);                          /* those that wait look again */
void        px_wait(void);                          /* let the others go on, then look again */
void        px_go(void);                            /* the waiting is over */
int         px_busy(unsigned core);                 /* percent of the last second this core has worked */

/* the emulator gives (psx.c) */
void psx_main(void *unused);                        /* core 1, does not return */
int  psx_speed(void);                               /* percent of real time, -1: no game runs */
int  psx_fps(void);                                 /* pictures the game has made in the last second */
const char *psx_corners(void);                      /* for the log */
const char *psx_pauses(void);                       /* for the log: the game itself stood still */
unsigned psx_longest(void);                         /* the longest time for one picture since it was asked last, us */
int  FilesLoading(void);                            /* the kernel: a game is being read into memory, 1 + the MB so far; 0: no */
int  psx_rate(void);                                /* of the console, in thousandths of Hz, 0: no game */
int  px_net_changed(void);                          /* once after files came, went or changed over the network */
int  px_in_use(const char *path);                   /* for the network: 1: this file is being played */
extern int px_folder_mounts;
extern const uint8_t px_font[256 * 16];
#ifdef __cplusplus
}
#endif
#endif
