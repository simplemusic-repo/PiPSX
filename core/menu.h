/* menu.h -- the menu of PiPSX and its settings */
#ifndef MENU_H
#define MENU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { SND_AUTO, SND_HDMI, SND_USB, SND_JACK, SND_OFF, SND_COUNT };
enum { SHAPE_AUTO, SHAPE_4_3, SHAPE_5_4, SHAPE_16_10, SHAPE_16_9, SHAPE_COUNT };
enum { FILTER_SHARP, FILTER_SOFT, FILTER_TUBE, FILTER_COUNT };
enum { PADTYPE_DUALSHOCK, PADTYPE_DIGITAL, PADTYPE_COUNT };

#define PAD_FUNCTIONS 16        /* the buttons of a PlayStation controller, FN_ */
enum { FN_UP, FN_DOWN, FN_LEFT, FN_RIGHT, FN_CROSS, FN_CIRCLE, FN_SQUARE, FN_TRIANGLE,
       FN_L1, FN_R1, FN_L2, FN_R2, FN_L3, FN_R3, FN_SELECT, FN_START };
#define MOUSE_SPEEDS 5
#define PAD_MAPS 8              /* controllers whose buttons have been set by hand */

typedef struct {
    int language;               /* 0 German, 1 English */
    int speed;                  /* show the speed in the corner */
    int sound;                  /* SND_ */
    int volume;                 /* 0..10 */
    int shape;                  /* SHAPE_: form of the monitor */
    int border;                 /* 0: none, 1: narrow, 2: wide */
    int follow;                 /* 1: the monitor runs at the rate of the game */
    int bluetooth;              /* the Pi's own radio, for controllers */
    int gpiojoy;                /* 0, 1 or 2 Atari joysticks on the GPIO pins */
    int res;                    /* 0..3: 1 to 4 times the resolution */
    int steady;                 /* no trembling: 0 no, 1 corners, 2 textures too */
    int texture;                /* smooth textures: 0 no, 1 those of 3D objects, 2 all */
    int colors;                 /* full colours instead of 15 bits */
    int filter;                 /* FILTER_: how the picture gets to the size of the monitor */
    int dither;                 /* the console's own dithering */
    int skip;                   /* leave out pictures when a game is too heavy */
    int smooth;                 /* 0 raw, 1 linear, 2 as the console: how sound is resampled */
    int reverb;
    int bootlogo;               /* start through the BIOS with its picture */
    int hle;                    /* always the built-in BIOS */
    int clock;                  /* processor of the console: 0 as it was, 1 faster, 2 much faster */
    int slowcd;                 /* 1: the laser takes as long as on the console */
    int sharedcard;             /* slot 1: one card for all games instead of one for each */
    int padtype[2];             /* PADTYPE_ */
    int swap;                   /* the first controller is player 2 */
    int mouse;                  /* the PlayStation's mouse: 0 no, 1 in port 1, 2 in port 2 if nobody is there */
    int mousespeed;             /* 0 to MOUSE_SPEEDS - 1 */
    int keyboard;               /* plays as 1 or 2, 0: does not play */
    int keys[PAD_FUNCTIONS];    /* its keys: scan codes, 0: none */
    char mapname[PAD_MAPS][32]; /* a controller, by its name */
    signed char map[PAD_MAPS][PAD_FUNCTIONS];   /* bit of pad.h for every function, -1: none */
} px_options;
extern px_options options;      /* sys/pipsx.ini */
void options_load(void);
void options_save(void);
void options_text(char *b, size_t size);     /* all of them, for the log */
void options_defaults(void);

/* scan codes set 1, 0x100: with E0; 1: the key belongs to the menu */
int  menu_key(int down, unsigned scan);
void menu_mouse(int there, int dx, int dy, int wheel, unsigned buttons);     /* core 0, often: what the mouse did; buttons: 1 left, 2 right, 4 middle */
void menu_pads(void);                   /* core 0, often: what the controllers do */
int  menu_is_open(void);
void menu_say(const char *text);        /* a message, at the bottom of the menu */
int  menu_dirty(void);                  /* something to draw? */
void menu_draw(uint32_t *pixels);       /* menu_w x menu_h, 0xRRGGBB */
#define MENU_W 960
#define MENU_H_ 720

/* the kernel gives */
enum { ACT_RESTART_PI, ACT_POWER_OFF, ACT_TONE };
void menu_action(int action);
void menu_info(char *text, unsigned size);      /* one line about the Pi */
const char *menu_sound(void);                   /* what plays the sound, or why it does not */
#ifdef __cplusplus
}
#endif
#endif
