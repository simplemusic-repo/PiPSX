//
// usbinput.h -- USB controllers, keyboards and mice
//
#ifndef _usbinput_h
#define _usbinput_h
#include <circle/types.h>

struct TInputKeys { u8 ucModifiers, Keys[6]; };		// what is held on one keyboard

void InputInitialize (void);				// before USB starts
void InputUpdate (void);				// core 0, often
// what the mouse did since the last call; false: there is none. Buttons: 1 left, 2 right, 4 middle; wheel up is positive
bool InputMouse (int *pX, int *pY, int *pWheel, unsigned *pButtons);

// kernel.cpp: what is held now (interrupt)
void InputKeys (TInputKeys *pLast, u8 ucModifiers, const u8 *pKeys);
#endif
