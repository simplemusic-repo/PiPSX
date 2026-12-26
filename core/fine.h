/*
 * fine.h -- the improved picture. The renderer of PCSX-ReARMed goes on drawing the
 * real video memory; beside it this one draws everything once more into a memory of
 * its own: with more points, exact corners, smooth textures and full colours.
 */
#ifndef PIPSX_FINE_H
#define PIPSX_FINE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int scale;                  /* 0: off, 1..4: so many points for one of the console, each way */
    int steady;                 /* 0: corners as on the console, 1: exact, 2: textures right in depth too */
    int smooth;                 /* textures; 0: no, 1: those of 3D objects, 2: all */
    int colors;                 /* 1: full colours, 0: 15 bits as the console */
    int dither;                 /* with 15 bits: its pattern */
} fine_config;

extern int fine_on;
void fine_setup(const fine_config *c, uint16_t *vram);          /* the GPU has to be idle */

/* on the core of the PlayStation */
void fine_vertex(int sx, int sy, float x, float y, float z);    /* the GTE has worked out a corner */
void fine_corner(uint32_t at, int sx, int sy, float x, float y, float z);        /* it has gone to the memory */
void fine_load(uint32_t at, uint32_t reg);                      /* a word goes from here ... */
/* z of a corner: 0: not known; above: x, y are where it is on the screen; below: the depth is
   z + FINE_SPACE, also behind the eye, and x, y are still to be divided by it */
#define FINE_SPACE 131072.f
void fine_save(uint32_t at, uint32_t v, uint32_t reg);          /* ... to there */
int  fine_known(uint32_t at, int reg, uint32_t *v, float *x, float *y, float *z);    /* what is known of it */
void fine_take(uint32_t reg, int sx, int sy, float x, float y, float z);        /* from the GTE to a register */
void fine_frame(void);                                          /* another 1/50 or 1/60 s */
void fine_note(unsigned pos, const uint32_t *list, int words);  /* these commands go to the queue, there */
extern struct fine_odd { int cmd, n; uint32_t xy[4]; float z[4]; } fine_odd;     /* the last one where only some were known */
extern unsigned fine_count[4];                                  /* how the corners of the polygons were found */
extern int  fine_deep;                                          /* textures with depth are wanted, and the corners of this game can be relied on */
extern const char *fine_ram;                                    /* the 2 MB of the console */
uint16_t *fine_idle(void);                                      /* gpu.c: waits for the GPU; the video memory */
extern int fine_lines;                                          /* of the console, in the picture */
int  fine_show(int src_x, int src_y, int x, int y, int w, int h, int w_out, int h_out);
extern int fine_shown;

/* on the core of the GPU */
void fine_ecmds(const uint32_t *ex);
void fine_list(const uint32_t *list, int words, int pos);       /* pos: in the queue, -1: not from there */
void fine_upload(int x, int y, int w, int h);                   /* the video memory has changed there */
void fine_copy(int sx, int sy, int dx, int dy, int w, int h, int set_mask);
extern int fine_copying;                                        /* fine_upload () does nothing */

/* the program around it */
void fine_picture(const uint32_t *pixels, unsigned pitch, unsigned w, unsigned h);
void fine_wait(void);
void fine_go(void);
void fine_wake(void);
void fine_turn(void);
int  fine_helper(void (*f)(void *));                            /* start it on the other cores; how many */
#ifdef __cplusplus
}
#endif
#endif
