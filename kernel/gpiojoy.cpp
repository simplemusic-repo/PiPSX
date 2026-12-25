//
// gpiojoy.cpp -- one or two passive Atari/Commodore DB9 joysticks on the GPIO pins,
// wired like BMC64's GPIO Config 1 and Pi4000 (contributed there by mcgurk, PR #33).
// The switches pull a pin to ground, the Pi's pull-ups do the rest. Off: no pin is touched.
//
#include "../core/menu.h"
#include "../core/pad.h"
#include <circle/gpiopin.h>
#include <circle/logger.h>

// BCM numbers: up, down, left, right, fire
static const unsigned Pins[2][5] = { { 17, 18, 27, 22, 23 }, { 5, 6, 12, 13, 19 } };
static const u32 Bits[5] = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, 1u << 0 };	// fire: the south button

static CGPIOPin *s_pPin[2][5];
static int s_nSticks;

void GpioJoyUpdate (void)
{
	int nWant = options.gpiojoy >= 1 && options.gpiojoy <= 2 ? options.gpiojoy : 0;
	if (nWant > s_nSticks)			// pins become inputs with pull-ups only when asked for
	{
		for (int j = s_nSticks; j < nWant; j++)
			for (int k = 0; k < 5; k++)
				if (!s_pPin[j][k]) s_pPin[j][k] = new CGPIOPin (Pins[j][k], GPIOModeInputPullUp);
		CLogger::Get ()->Write ("gpiojoy", LogNotice, "%d Atari joystick%s on the GPIO pins", nWant, nWant == 1 ? "" : "s");
	}
	for (int j = nWant; j < s_nSticks; j++) pad_set (8 + j, 0, 0, 0, 0);
	if (nWant < s_nSticks) CLogger::Get ()->Write ("gpiojoy", LogNotice, "%d Atari joystick%s on the GPIO pins", nWant, nWant == 1 ? "" : "s");
	s_nSticks = nWant;

	for (int j = 0; j < s_nSticks; j++)
	{
		u32 nBits = 0;
		for (int k = 0; k < 5; k++)
			if (s_pPin[j][k] && s_pPin[j][k]->Read () == LOW) nBits |= Bits[k];
		if ((nBits & PAD_UP) && (nBits & PAD_DOWN)) nBits &= ~(PAD_UP | PAD_DOWN);	// a broken stick or wiring
		if ((nBits & PAD_LEFT) && (nBits & PAD_RIGHT)) nBits &= ~(PAD_LEFT | PAD_RIGHT);
		pad_set_name (8 + j, "Atari joystick (GPIO)");
		pad_set_right (8 + j, 1, 0, 0);
		pad_set (8 + j, 1, nBits, 0, 0);
	}
}
