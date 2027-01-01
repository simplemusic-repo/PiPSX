/* psx.h -- the PlayStation as the menu sees it. The menu (core 0) asks for something,
   the emulator (core 1) does it between two pictures. */
#ifndef PX_PSX_H
#define PX_PSX_H
#include <stdint.h>

enum { DO_NOTHING, DO_START, DO_STOP, DO_RESET, DO_SAVE, DO_LOAD, DO_DISC, DO_OPTIONS };
void psx_do(int what, int n, const char *path);         /* START: path; SAVE, LOAD: n = slot; DISC: n */
int  psx_doing(void);                                   /* DO_, as long as it is not finished */
int  psx_result(void);                                  /* of the last one: 1 done, 0 failed */
void psx_pause(int on);
int  psx_running(void);                                 /* a game is loaded */
const char *psx_title(void);                            /* its file, without folder and ending */
int  psx_discs(void);                                   /* how many the game has */
int  psx_disc(void);
const char *psx_error(void);                            /* what the emulator said last */

/* what the controllers do, for the two players: bit RETRO_DEVICE_ID_JOYPAD_... and sticks */
extern volatile struct psx_input { uint32_t bits; int16_t lx, ly, rx, ry; int there, mouse; } psx_input[2];
/* the mouse: how far it went since the game asked last; buttons: 1 left, 2 right */
extern volatile struct psx_mouse { int dx, dy; unsigned buttons; } psx_mouse;

#define SLOTS 10
#define THUMB_W 160
#define THUMB_H 120
/* the picture of a saved state; 0: there is none */
int  state_thumb(int slot, uint16_t *rgb565, uint32_t *when);
#endif
