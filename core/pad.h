/* pad.h -- game controllers: USB, Bluetooth, joysticks on the GPIO pins, the keyboard */
#ifndef PX_PAD_H
#define PX_PAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* bit n: 0 south (cross, B), 1 east, 2 west, 3 north, 4 L1, 5 R1, 6 L2, 7 R2, 8 share, 9 options,
   10 left stick, 11 right stick, 12 PS / home, 13-15 more; 16 left, 17 right, 18 up, 19 down.
   A pad that Circle does not know has its buttons in its own order. */
#define PAD_LEFT    (1u << 16)
#define PAD_RIGHT   (1u << 17)
#define PAD_UP      (1u << 18)
#define PAD_DOWN    (1u << 19)
#define PAD_HOME    (1u << 12)
#define PAD_BITS    20

#define PAD_SLOTS 18            /* 0-3 USB, 4-7 Bluetooth, 8-9 joysticks on the GPIO pins, 10-13 second pads of twin USB adapters,
                                   14-17 USB controllers with a protocol of their own (kernel/usbinput.cpp) */
typedef struct { int there, known, x, y, rx, ry; uint32_t bits; char name[32]; } pad_t;
extern pad_t pads[PAD_SLOTS];
void pad_set_name(int slot, const char *name);                          /* the device's own name */
void pad_set(int slot, int there, uint32_t bits, int x, int y);         /* core 0; -32768 to 32767 */
void pad_set_right(int slot, int known, int rx, int ry);                /* right stick; known: its buttons are in the order above */
int  pad_there(void);

/* kernel/bluetooth.c */
void        bt_status(char *text, int english);
int         bt_ready(void);
int         bt_scanning(void);
int         bt_scan_left(void);
int         bt_found(void);
const char *bt_found_name(int i);
int         bt_paired(void);
void        bt_scan(void);
void        bt_pair(int i);
void        bt_forget(void);

#ifdef __cplusplus
}
#endif
#endif
