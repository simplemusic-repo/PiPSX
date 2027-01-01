//
// btport.cpp -- the kernel side of bluetooth.c, and the USB pads
//
#include "kernel.h"
#include "btport.h"
#include "storage.h"
#include "../core/pad.h"
#include <circle/bcm2835int.h>
#include <circle/bcmpropertytags.h>
#include <circle/gpiopin.h>
#include <circle/machineinfo.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/usb/usbdevice.h>
#include <circle/usb/usbfunction.h>
#include <circle/util.h>
#include <circle/usb/usbgamepad.h>
#include <stdarg.h>

uint64_t bt_micros (void) { return CTimer::GetClockTicks64 (); }
void bt_critical (int bEnter) { if (bEnter) EnterCritical (IRQ_LEVEL); else LeaveCritical (); }
uint32_t bt_uart_clock (void) { return CMachineInfo::Get ()->GetClockRate (CLOCK_ID_UART); }

void bt_take_uart (void)
{
	CKernel::Get ()->LogBuffer ().SerialOff ();
	CKernel::Get ()->Interrupt ().ConnectIRQ (ARM_IRQ_UART, [] (void *) { bt_interrupt (); }, nullptr);
}

int bt_gpio (uint32_t nGPIO, uint32_t nState)
{
#if RASPPI == 3
	// the Zero 2 W has no chip for more lines: there they are pins of the processor itself
	if (CMachineInfo::Get ()->GetMachineModel () == MachineModelZero2W)
	{
		static CGPIOPin *s_pPin[2];		// 128: Bluetooth on, 129: WLAN on
		unsigned n = nGPIO & 1;
		if (!s_pPin[n]) s_pPin[n] = new CGPIOPin (42 - n, GPIOModeOutput);
		s_pPin[n]->Write (nState ? HIGH : LOW);
		return 0;
	}
#endif
	struct { TPropertyTag Tag; u32 nGPIO, nDirection, nPolarity, nTermEnable, nTermPullUp, nState; } PACKED Config;
	memset (&Config, 0, sizeof Config);
	Config.nGPIO = nGPIO;
	Config.nDirection = 1;
	Config.nState = nState;
	CBcmPropertyTags Tags;
	return Tags.GetTag (0x00038043, &Config, sizeof Config, 24) ? 0 : -1;	// SET_GPIO_CONFIG
}

int bt_load (const char *pName, void *pTo, int nMax) { CString Path; Path.Format ("SD:/sys/%s", pName); return StorageLoad (Path, pTo, nMax); }
int bt_save (const char *pName, const void *pFrom, int nSize) { CString Path; Path.Format ("SD:/sys/%s", pName); return StorageSave (Path, pFrom, nSize) ? 0 : -1; }

void kprintf (const char *pFormat, ...)
{
	CString Text;
	va_list Args;
	va_start (Args, pFormat);
	Text.FormatV (pFormat, Args);
	va_end (Args);
	size_t n = Text.GetLength ();
	if (n && ((const char *) Text)[n - 1] == '\n') ((char *) (const char *) Text)[n - 1] = 0;
	static const struct { const char *pTag, *pName; } Tags[] = { { "[BT] ", "bluetooth" }, { "[WLAN] ", "wlan" }, { "[NET] ", "net" }, { "[SMB] ", "smb" } };
	for (auto &t : Tags)
		if (strncmp (Text, t.pTag, strlen (t.pTag)) == 0) { CLogger::Get ()->Write (t.pName, LogNotice, "%s", (const char *) Text + strlen (t.pTag)); return; }
	CLogger::Get ()->Write ("net", LogNotice, "%s", (const char *) Text);
}

// ---------------- USB pads ----------------

static CUSBGamePadDevice * volatile s_pPad[4];
static TGamePadState s_State[8];		// 0-3: the USB pads, 4-7: the second pad of a twin adapter
static volatile bool s_bNew[8], s_bThere[8];

static int Scale (const TGamePadState &S, int i)
{
	if (i >= S.naxes || S.axes[i].maximum <= S.axes[i].minimum) return 0;
	return (int) ((s64) (S.axes[i].value - S.axes[i].minimum) * 65535 / (S.axes[i].maximum - S.axes[i].minimum)) - 32768;
}

static void PadStatus (unsigned n, const TGamePadState *pState)
{
	unsigned k = (n & 0xFF) + ((n >> 8) ? 4 : 0);
	if ((n & 0xFF) < 4 && k < 8) { s_State[k] = *pState; s_bNew[k] = true; s_bThere[k] = true; }
}

static void PadRemoved (CDevice *, void *pIndex)
{
	unsigned i = (unsigned) (uintptr) pIndex;
	s_pPad[i] = nullptr;
	s_bNew[i] = s_bNew[i + 4] = true;
}

void PadsUpdate (CDeviceNameService &rNames)
{
	static unsigned s_nLogged;
	static u32 s_nLast[8];
	for (unsigned i = 0; i < 4; i++)
	{
		if (!s_pPad[i])
		{
			CUSBGamePadDevice *p = (CUSBGamePadDevice *) rNames.GetDevice ("upad", i + 1, FALSE);
			if (!p) continue;
			s_State[i] = *p->GetInitialState ();
			if (!(p->GetProperties () & GamePadPropertyIsKnown))	// it has not spoken yet: nothing is held
			{
				for (int a = 0; a < s_State[i].naxes; a++) s_State[i].axes[a].value = (s_State[i].axes[a].minimum + s_State[i].axes[a].maximum + 1) / 2;
				for (int h = 0; h < s_State[i].nhats; h++) s_State[i].hats[h] = -1;
				s_State[i].buttons = 0;
			}
			s_bThere[i + 4] = false;			// a twin's second pad counts once it has spoken
			s_pPad[i] = p;
			s_bNew[i] = true;
			p->RegisterRemovedHandler (PadRemoved, (void *) (uintptr) i);
			p->RegisterStatusHandler (PadStatus);
			CLogger::Get ()->Write ("pad", LogNotice, "pad %u found, %d buttons, %d axes, %d hats, properties %x", i + 1, s_State[i].nbuttons, s_State[i].naxes, s_State[i].nhats, p->GetProperties ());
		}
	}
	for (unsigned k = 0; k < 8; k++)
	{
		if (!s_bNew[k]) continue;
		unsigned i = k & 3;
		EnterCritical (IRQ_LEVEL);
		TGamePadState S = s_State[k];
		CUSBGamePadDevice *p = s_pPad[i];
		bool bThere = p != nullptr && (k < 4 || s_bThere[k]);
		s_bNew[k] = false;
		LeaveCritical ();
		u32 nBits = 0;
		if (p && p->GetProperties () & GamePadPropertyIsKnown)
		{
			static const struct { u32 nFrom, nTo; } Map[] = {
				{ GamePadButtonA, 1 << 0 }, { GamePadButtonB, 1 << 1 }, { GamePadButtonX, 1 << 2 }, { GamePadButtonY, 1 << 3 },
				{ GamePadButtonLB, 1 << 4 }, { GamePadButtonRB, 1 << 5 }, { GamePadButtonLT, 1 << 6 }, { GamePadButtonRT, 1 << 7 },
				{ GamePadButtonSelect | GamePadButtonMinus, 1 << 8 }, { GamePadButtonStart | GamePadButtonPlus, 1 << 9 },
				{ GamePadButtonL3, 1 << 10 }, { GamePadButtonR3, 1 << 11 }, { GamePadButtonGuide, 1 << 12 },
				{ GamePadButtonLeft, PAD_LEFT }, { GamePadButtonRight, PAD_RIGHT }, { GamePadButtonUp, PAD_UP }, { GamePadButtonDown, PAD_DOWN } };
			for (auto &m : Map) if (S.buttons & m.nFrom) nBits |= m.nTo;
		}
		else
		{
			nBits = S.buttons & 0xFFFF;		// a simple pad: in its own order
			static const u32 Hat[8] = { PAD_UP, PAD_UP | PAD_RIGHT, PAD_RIGHT, PAD_DOWN | PAD_RIGHT, PAD_DOWN, PAD_DOWN | PAD_LEFT, PAD_LEFT, PAD_UP | PAD_LEFT };
			if (S.nhats && S.hats[0] >= 0 && S.hats[0] < 8) nBits |= Hat[S.hats[0]];
		}
		int x = Scale (S, 0), y = Scale (S, 1);
		// Many adapters give the directions of a controller without sticks (or with its
		// Analog light off) as a stick that is only ever in the middle or at an end. Games
		// without support for sticks would not notice them: then it is the cross.
		static bool s_bStick[8];
		if (!(p && p->GetProperties () & GamePadPropertyIsKnown))
		{
			bool bMiddle = true;
			for (int a = 0; a < 4 && a < S.naxes; a++)
			{
				int v = Scale (S, a);
				if (v > -32000 && v < 32000 && (v < -1500 || v > 1500)) s_bStick[k] = true;	// somewhere between
				if (v < -1500 || v > 1500) bMiddle = false;
			}
			if (bMiddle && s_bStick[k] && !(nBits & (PAD_LEFT | PAD_RIGHT | PAD_UP | PAD_DOWN)) && S.axes[0].value == 0x80 && S.axes[1].value == 0x80) s_bStick[k] = false;
			if (!s_bStick[k])
			{
				nBits |= (x < -16000 ? PAD_LEFT : 0) | (x > 16000 ? PAD_RIGHT : 0) | (y < -16000 ? PAD_UP : 0) | (y > 16000 ? PAD_DOWN : 0);
				x = y = 0;
			}
		}
		u32 nSeen = nBits | (x < -16000 ? PAD_LEFT : 0) | (x > 16000 ? PAD_RIGHT : 0) | (y < -16000 ? PAD_UP : 0) | (y > 16000 ? PAD_DOWN : 0);
		if (bThere && nSeen != s_nLast[k] && s_nLogged < 60)	// what PiPSX makes of the pad, for the log
		{
			s_nLogged++;
			CLogger::Get ()->Write ("pad", LogNotice, "pad %u%s: buttons %03x, cross %s%s%s%s", i + 1, k >= 4 ? "b" : "", nSeen & 0x1FFF,
						nSeen & PAD_LEFT ? "left " : "", nSeen & PAD_RIGHT ? "right " : "", nSeen & PAD_UP ? "up " : "", nSeen & PAD_DOWN ? "down" : "");
		}
		s_nLast[k] = nSeen;
		if (p && bThere)
		{
			CUSBFunction *pFunc = p;
			const char *pName = pFunc->GetDevice () ? pFunc->GetDevice ()->GetProductName () : "";
			pad_set_name (k < 4 ? (int) k : 10 + (int) i, pName[0] ? pName : "USB");
		}
		// the right stick: axes 2 and 3, also for most adapters
		bool bKnown = p && p->GetProperties () & GamePadPropertyIsKnown;
		pad_set_right (k < 4 ? (int) k : 10 + (int) i, bKnown, S.naxes >= 4 ? Scale (S, 2) : 0, S.naxes >= 4 ? Scale (S, 3) : 0);
		pad_set (k < 4 ? (int) k : 10 + (int) i, bThere, nBits, x, y);
	}
}
