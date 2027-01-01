//
// usbinput.cpp -- USB controllers, keyboards and mice, after Pi4000
//
// Circle asks InputHook() about every interface of a new device. What is ours gets a
// CInput: controllers of Microsoft, Sony and Nintendo and their look-alikes of any
// maker (padproto.h), HID controllers with several kinds of reports (btpad.h),
// keyboards with and without the boot protocol (usbkbd.h), mice with their own report
// format (usbmouse.h). Plain HID controllers and the twin adapters stay with Circle's
// driver (btport.cpp).
//
// Reports come in an interrupt of core 0; InputUpdate() hands them on from the loop.
//
#include "usbinput.h"
#include "padproto.h"
#include "btpad.h"
#include "usbkbd.h"
#include "usbmouse.h"
#include "../core/pad.h"
#include <circle/logger.h>
#include <circle/macros.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/usb/usb.h>
#include <circle/usb/usbhid.h>
#include <circle/usb/usbdevice.h>
#include <circle/usb/usbhiddevice.h>
#include <circle/usb/usbhostcontroller.h>
#include <circle/util.h>

static const char From[] = "input";

enum TKind { KindX360, KindReceiver, KindGIP, KindXbox, KindPS3, KindPS4, KindPS5, KindSwitch, KindHID, KindKeyboard, KindMouse, KindNothing };
static const char *const s_pKind[] = { "Xbox 360 controller", "Xbox 360 receiver", "Xbox One controller", "first Xbox's controller", "PlayStation 3 controller",
				       "PlayStation 4 controller", "PlayStation 5 controller", "Switch Pro controller", "controller", "keyboard", "mouse", "" };

#define SLOT_FIRST	14		// pad.h
#define SLOTS		4
#define DEVICES		16		// a receiver counts four times
#define DESCRIPTOR_MAX	1024

class CInput;
static CInput *s_pInput[DEVICES];
static bool s_bSlotUsed[SLOTS];
static volatile int s_nMouseX, s_nMouseY, s_nMouseWheel;
static volatile unsigned s_nMouseButtons, s_nMousePressed, s_nMice;	// pressed: since the last call

static unsigned VendorOf (CUSBFunction *p) { return p->GetDevice ()->GetDeviceDescriptor ()->idVendor; }
static unsigned ProductOf (CUSBFunction *p) { return p->GetDevice ()->GetDeviceDescriptor ()->idProduct; }

// the report descriptor of an interface; its length, 0: none
static unsigned ReadDescriptor (CUSBFunction *pFunction, u8 *pBuffer)
{
	CUSBFunction Copy (pFunction);			// the search for it goes forward only
	const TUSBHIDDescriptor *pHID = (const TUSBHIDDescriptor *) Copy.GetDescriptor (DESCRIPTOR_HID);
	if (!pHID || pHID->wReportDescriptorLength < 8 || pHID->wReportDescriptorLength > DESCRIPTOR_MAX) return 0;
	unsigned nLength = pHID->wReportDescriptorLength;
	u8 *p = new u8[nLength + 64];
	int nResult = Copy.GetHost ()->GetDescriptor (Copy.GetEndpoint0 (), pHID->bReportDescriptorType, DESCRIPTOR_INDEX_DEFAULT, p, nLength,
						      REQUEST_IN | REQUEST_TO_INTERFACE, Copy.GetInterfaceNumber ());
	if (nResult > 0) memcpy (pBuffer, p, nLength = nResult);
	delete [] p;
	return nResult > 0 ? nLength : 0;
}

// the packet size of its interrupt IN endpoint
static unsigned PacketSize (CUSBFunction *pFunction)
{
	CUSBFunction Copy (pFunction);
	const TUSBEndpointDescriptor *p;
	while ((p = (const TUSBEndpointDescriptor *) Copy.GetDescriptor (DESCRIPTOR_ENDPOINT)) != 0)
		if ((p->bmAttributes & 3) == 3 && (p->bEndpointAddress & 0x80)) return p->wMaxPacketSize & 0x7FF;
	return 0;
}

// what there is in a report descriptor
struct TContents { unsigned nIDs, nIDBits; bool bTwin, bPad, bAxes; };
static TContents LookInto (const u8 *d, unsigned n)
{
	TContents C = { 0, 0, false, pp_hid_is_pad (d, n) != 0, false };
	u8 IDs[16];
	unsigned nPage = 0;
	for (unsigned i = 0; i < n; )
	{
		unsigned c = d[i], k = (c & 3) == 3 ? 4 : c & 3, v = k && i + 1 < n ? d[i + 1] : 0;
		if (c == 0xFE) break;
		if ((c & 0xFC) == 0x04) nPage = v;
		if ((c & 0xFC) == 0x08 && nPage == 1)
		{
			if (v == 4 || v == 5 || v == 8) C.bPad = true;
			if (v == 0x30 || v == 0x39) C.bAxes = true;
		}
		if ((c & 0xFC) == 0x84)
		{
			unsigned j = 0;
			while (j < C.nIDs && IDs[j] != v) j++;
			if (j == C.nIDs && C.nIDs < sizeof IDs) IDs[C.nIDs++] = v;
		}
		i += 1 + k;
	}
	if (n >= 16 && n % 2 == 0)			// two controllers described twice the same: Circle's driver knows them
	{
		unsigned nDiff = 0;
		for (unsigned i = 0; i < n / 2; i++) nDiff += d[i] != d[n / 2 + i];
		C.bTwin = nDiff <= 1;
	}
	return C;
}

class CInput : public CUSBHIDDevice
{
public:
	CInput (CUSBFunction *pFunction, TKind Kind, const u8 *pDescriptor = 0, unsigned nLength = 0)
	:	CUSBHIDDevice (pFunction), m_Kind (Kind), m_nSlot (-1), m_nIndex (-1), m_bNew (false), m_bPresent (Kind != KindReceiver),
		m_bLight (false), m_nDue (0), m_nLogged (0), m_nLast (0), m_bBootMouse (false)
	{
		memset (&m_State, 0, sizeof m_State);
		memset (&m_Script, 0, sizeof m_Script);
		memset (&m_Keyboard, 0, sizeof m_Keyboard);
		memset (&m_Wide, 0, sizeof m_Wide);
		memset (&m_Mouse, 0, sizeof m_Mouse);
		memset (&m_Pad, 0, sizeof m_Pad);
		memset (&m_Keys, 0, sizeof m_Keys);
		m_nDescriptor = nLength;
		m_pDescriptor = nLength ? new u8[nLength] : 0;
		if (nLength) memcpy (m_pDescriptor, pDescriptor, nLength);
		if (pp_is_ps4 (VendorOf (this), ProductOf (this))) m_bFound = SelectInterfaceByClass (3, 0, 0);	// behind its sound
		else m_bFound = true;
	}

	~CInput (void)
	{
		if (m_nIndex >= 0) s_pInput[m_nIndex] = 0;
		FreeSlot ();
		if (HasMouse () && m_nIndex >= 0) { s_nMice = s_nMice - 1; s_nMouseButtons = 0; }
		if (HasKeys () && m_nIndex >= 0) { static const u8 None[6] = { 0 }; InputKeys (&m_Keys, 0, None); }
		delete [] m_pDescriptor;
	}

	boolean Configure (void)
	{
		unsigned nPacket = PacketSize (this), nSize = nPacket;
		if (m_Kind == KindNothing || !m_bFound || nPacket < 3 || nPacket > 64) return FALSE;
		int nIndex = 0;
		while (nIndex < DEVICES && s_pInput[nIndex]) nIndex++;
		if (nIndex == DEVICES) return FALSE;

		if (m_Kind == KindKeyboard || m_Kind == KindMouse || m_Kind == KindHID)
		{
			// a boot keyboard with packets of 8 bytes has no room for anything else: nothing to ask it
			if (!m_pDescriptor && !(m_Kind == KindKeyboard && nPacket <= 8))
			{
				u8 *p = new u8[DESCRIPTOR_MAX];
				m_nDescriptor = ReadDescriptor (this, p);
				m_pDescriptor = p;
			}
			if (m_Kind == KindKeyboard && GetInterfaceSubClass () != 1)
			{
				if (!bm_kbd_parse (&m_Keyboard, m_pDescriptor, m_nDescriptor)) return FALSE;
				nSize = m_Keyboard.need;
				if (bm_mouse_parse (&m_Mouse, m_pDescriptor, m_nDescriptor) && m_Mouse.need > nSize) nSize = m_Mouse.need;
			}
			else if (m_Kind == KindKeyboard) bm_kbd_wide_init (&m_Wide, m_pDescriptor, m_nDescriptor, VendorOf (this));
			if (m_Kind == KindMouse)
			{
				if (bm_mouse_parse (&m_Mouse, m_pDescriptor, m_nDescriptor)) nSize = m_Mouse.need;
				else if (GetInterfaceSubClass () == 1) m_bBootMouse = true;
				else return FALSE;
			}
			if (m_Kind == KindHID)
			{
				bool bNintendo = VendorOf (this) == 0x2DC8;
				if (!btp_parse (&m_Pad, m_pDescriptor, m_nDescriptor, bNintendo)) return FALSE;
				nSize = 64;
			}
			nSize = (nSize + nPacket - 1) / nPacket * nPacket;	// whole packets: a longer one must not overrun
			if (nSize > 64) nSize = 64;
		}
		if (!CUSBHIDDevice::ConfigureHID (nSize)) return FALSE;

		unsigned nVendor = VendorOf (this), nProduct = ProductOf (this);
		if (m_bBootMouse) Control (REQUEST_OUT | REQUEST_CLASS | REQUEST_TO_INTERFACE, SET_PROTOCOL, BOOT_PROTOCOL, 0, 0);
		if (m_Kind == KindX360)
		{
			Control (0xC1, 1, 0x0100, 0, 20);		// many look-alikes log off without it
			pp_start (&m_Script, PP_X360, nVendor, nProduct);
		}
		if (m_Kind == KindGIP) pp_start (&m_Script, PP_GIP, nVendor, nProduct);
		if (m_Kind == KindSwitch) pp_start (&m_Script, PP_SWITCH, nVendor, nProduct);
		if (m_Kind == KindPS3)
		{
			static const u8 On[4] = { 0x42, 0x0C, 0, 0 };
			Control (0xA1, 1, 0x03F2, 0, 17);
			Control (0xA1, 1, 0x03F5, 0, 8);
			Control (0x21, 9, 0x03F4, On, 4);		// it says nothing before
		}
		m_nIndex = nIndex;
		if (HasMouse ()) s_nMice = s_nMice + 1;
		m_nDue = CTimer::GetClockTicks64 () + 20000;
		s_pInput[nIndex] = this;
		CLogger::Get ()->Write (From, LogNotice, "%s %04x:%04x%s%s", s_pKind[m_Kind], nVendor, nProduct, Name ()[0] ? ", " : "", Name ());
		if (m_Kind == KindKeyboard || m_Kind == KindMouse)
			CLogger::Get ()->Write (From, LogNotice, "%u bytes a packet, %s", nPacket, m_Keyboard.ok || m_Mouse.ok || m_Wide.k[0].ok ? "own report format" : "boot protocol");
		return StartRequest ();
	}

	// from the loop
	void Update (void)
	{
		u64 t = CTimer::GetClockTicks64 ();
		if (m_Kind == KindKeyboard || m_Kind == KindMouse) return;
		if (t >= m_nDue) Talk (t);

		EnterCritical (IRQ_LEVEL);
		pp_state S = m_State;
		bool bNew = m_bNew, bPresent = m_bPresent;
		u32 nShort = m_nSeen & ~S.b;			// down and up again since the last time: it counts all the same
		m_nSeen = 0;
		m_bNew = nShort != 0;
		LeaveCritical ();
		if (!bPresent) { FreeSlot (); return; }
		if (m_nSlot < 0)
		{
			for (int i = 0; i < SLOTS && m_nSlot < 0; i++) if (!s_bSlotUsed[i]) m_nSlot = i;
			if (m_nSlot < 0) return;
			s_bSlotUsed[m_nSlot] = true;
			pad_set_name (SLOT_FIRST + m_nSlot, Name ()[0] ? Name () : s_pKind[m_Kind]);
			bNew = true;
			m_bLight = true;
		}
		if (!bNew) return;
		S.b |= nShort;
		if (S.b != m_nLast && m_nLogged < 30)
		{
			m_nLogged++;
			CLogger::Get ()->Write (From, LogNotice, "controller %d: buttons %04x, cross %s%s%s%s", m_nSlot + 1, S.b & 0xFFFF, S.b & DIR_L ? "left " : "",
						S.b & DIR_R ? "right " : "", S.b & DIR_U ? "up " : "", S.b & DIR_D ? "down" : "");
		}
		m_nLast = S.b;
		pad_set_right (SLOT_FIRST + m_nSlot, 1, S.rx, S.ry);
		pad_set (SLOT_FIRST + m_nSlot, 1, S.b, S.x, S.y);	// DIR_ are PAD_LEFT and so on
	}

private:
	const char *Name (void) { return GetDevice ()->GetProductName (); }
	bool HasKeys (void) const { return m_Kind == KindKeyboard; }
	bool HasMouse (void) const { return m_bBootMouse || m_Mouse.ok; }

	void FreeSlot (void)
	{
		if (m_nSlot < 0) return;
		pad_set (SLOT_FIRST + m_nSlot, 0, 0, 0, 0);
		s_bSlotUsed[m_nSlot] = false;
		m_nSlot = -1;
	}

	void Control (u8 ucType, u8 ucRequest, u16 usValue, const u8 *pData, unsigned nSize)
	{
		DMA_BUFFER (u8, Buffer, 64);
		memset (Buffer, 0, sizeof Buffer);
		if (pData) memcpy (Buffer, pData, nSize);
		GetHost ()->ControlMessage (GetEndpoint0 (), ucType, ucRequest, usValue, GetInterfaceNumber (), nSize ? Buffer : 0, nSize);	// a no is no harm
	}

	// what the controller wants to hear, one packet at a time
	void Talk (u64 t)
	{
		u8 Out[64];
		unsigned n = 0;
		if (m_Kind == KindReceiver)
		{
			static const u8 Query[12] = { 8, 0, 15, 0xC0 };
			static u64 s_nAsked;				// not all four channels at once
			if (!m_bAsked && t - s_nAsked < 30000) return;
			if (!m_bAsked) { s_nAsked = t; memcpy (Out, Query, n = sizeof Query); m_bAsked = true; }
			else if (m_nSlot >= 0 && m_bLight)
			{
				memset (Out, 0, n = 12);
				Out[2] = 8; Out[3] = 0x46 + m_nSlot;
				m_bLight = false;
			}
		}
		else
		{
			if (m_Kind == KindX360 && m_nSlot < 0) return;
			EnterCritical (IRQ_LEVEL);
			n = pp_next (&m_Script, Out, t / 1000);
			LeaveCritical ();
			if (m_Kind == KindX360 && n == 3) Out[2] = 6 + m_nSlot;
		}
		m_nDue = t + 12000;
		if (n) SendToEndpointOutAsync (Out, n);
	}

	void MouseReport (const int o[4])
	{
		s_nMouseX = s_nMouseX + o[1];
		s_nMouseY = s_nMouseY + o[2];
		s_nMouseWheel = s_nMouseWheel + o[3];
		s_nMouseButtons = o[0];
		s_nMousePressed = s_nMousePressed | o[0];
	}

	void ReportHandler (const u8 *pReport, unsigned nReportSize)		// interrupt
	{
		if (!pReport || !nReportSize || m_nIndex < 0) return;
		u8 d[64];
		unsigned n = nReportSize < sizeof d ? nReportSize : sizeof d;
		memcpy (d, pReport, n);
		if (n < sizeof d) memset (d + n, 0, sizeof d - n);

		if (m_Kind == KindKeyboard || m_Kind == KindMouse)
		{
			u8 k[8];
			int o[4];
			if (m_bBootMouse)
			{
				if (n < 3) return;
				o[0] = d[0] & 7; o[1] = (s8) d[1]; o[2] = (s8) d[2]; o[3] = 0;
				MouseReport (o);
			}
			else if (m_Mouse.ok && bm_mouse_read (&m_Mouse, d, n, o)) MouseReport (o);
			else if (m_Keyboard.ok) { if (bm_kbd_read (&m_Keyboard, d, n, k)) InputKeys (&m_Keys, k[0], k + 2); }
			else if (m_Kind == KindKeyboard)
			{
				if (bm_kbd_wide_read (&m_Wide, d, n, k)) InputKeys (&m_Keys, k[0], k + 2);
				else if (n >= 8) InputKeys (&m_Keys, d[0], d + 2);
			}
			return;
		}

		if (m_nRaw < 12)						// the first ones go to the log
		{
			CString Text, Byte;
			for (unsigned i = 0; i < n && i < 20; i++) { Byte.Format ("%02x ", d[i]); Text.Append (Byte); }
			CLogger::Get ()->Write (From, LogNotice, "report, %u bytes: %s", nReportSize, (const char *) Text);
			m_nRaw++;
		}
		pp_state S = m_State;
		int bOwn = 0;
		if (m_Script.talk) pp_heard (&m_Script, d, n);
		switch (m_Kind)
		{
		case KindX360:	bOwn = pp_x360 (d, n, &S); break;
		case KindGIP:	bOwn = pp_gip (d, n, &S); break;
		case KindXbox:	bOwn = pp_xbox (d, n, &S); break;
		case KindPS3:	bOwn = pp_ps3 (d, n, &S); break;
		case KindPS4:	bOwn = pp_ps4 (d, n, 0, &S); break;
		case KindPS5:	bOwn = pp_ps4 (d, n, 1, &S); break;
		case KindSwitch: bOwn = pp_switch (d, n, &S); break;
		case KindReceiver:
			if (n < 2) return;
			if (d[0] & 8)						// somebody came or went
			{
				m_bPresent = (d[1] & 0x80) != 0;
				memset (&S, 0, sizeof S);
				bOwn = 1;
			}
			else if (d[0] == 0 && d[1] == 1 && n >= 24 && d[4] == 0)
			{
				bOwn = pp_x360 (d + 4, n - 4, &S);
				if (bOwn) m_bPresent = true;
			}
			break;
		case KindHID:
			{
				u32 nRaw;
				int nDir;
				unsigned nSkip = m_Pad.ids ? 1 : 0;
				if (!btp_read (&m_Pad, d[0], d + nSkip, n - nSkip, &nRaw, &nDir)) return;
				S.b = nRaw | (nDir & 1 ? DIR_L : 0) | (nDir & 2 ? DIR_R : 0) | (nDir & 4 ? DIR_U : 0) | (nDir & 8 ? DIR_D : 0);
				S.x = m_Pad.sx[0]; S.y = m_Pad.sx[1]; S.rx = m_Pad.sx[2]; S.ry = m_Pad.sx[3];
				bOwn = 1;
			}
			break;
		default: break;
		}
		if (!bOwn) return;
		m_State = S;
		m_nSeen |= S.b;
		m_bNew = true;
	}

private:
	TKind m_Kind;
	int m_nSlot, m_nIndex;
	bool m_bFound;
	volatile bool m_bNew, m_bPresent;
	bool m_bLight, m_bAsked = false;
	u64 m_nDue;
	unsigned m_nLogged, m_nLast, m_nRaw = 0;
	bool m_bBootMouse;
	u8 *m_pDescriptor;
	unsigned m_nDescriptor;
	pp_state m_State;
	u32 m_nSeen = 0;
	pp_script m_Script;
	btpad m_Pad;
	bm_kbd m_Keyboard;
	bm_kbd_wide m_Wide;
	bm_mouse m_Mouse;
	TInputKeys m_Keys;
};

// Circle has found a new interface: is it ours?
static CUSBFunction *InputHook (CUSBFunction *pInterface)
{
	const TUSBInterfaceDescriptor *d = pInterface->GetInterfaceDescriptor ();
	const u8 *x = (const u8 *) d;
	unsigned v = VendorOf (pInterface), p = ProductOf (pInterface);

	if (pp_is_ps4 (v, p))				// its first interface is a sound card; the constructor goes to the right one
		return new CInput (pInterface, d->bInterfaceNumber ? KindNothing : p == 0x0CE6 || p == 0x0DF2 ? KindPS5 : KindPS4);
	if (d->bAlternateSetting) return 0;
	if (d->bInterfaceClass == 3 && d->bInterfaceSubClass == 0)
	{
		if (pp_is_ps3 (v, p)) return new CInput (pInterface, KindPS3);
		if (pp_is_switch (v, p)) return new CInput (pInterface, KindSwitch);
	}
	if (v == 0x2DC8 && (p == 0x3106 || p == 0x310B)) return 0;			// Circle knows their ways
	if (pp_itf_xinput (x)) return new CInput (pInterface, KindX360);
	if (x[5] == 0xFF && x[6] == 0x5D && x[7] == 0x81) return new CInput (pInterface, KindReceiver);
	if (pp_itf_gip (x)) return new CInput (pInterface, d->bInterfaceNumber ? KindNothing : KindGIP);
	if (pp_itf_xbox (x)) return new CInput (pInterface, KindXbox);
	if (d->bInterfaceClass != 3) return 0;

	if (d->bInterfaceSubClass == 1 && d->bInterfaceProtocol == 1)
		return v == 0x03F0 && p == 0x1198 ? 0 : new CInput (pInterface, KindKeyboard);	// a mouse that says it is a keyboard
	if (d->bInterfaceSubClass == 1 && d->bInterfaceProtocol == 2) return new CInput (pInterface, KindMouse);

	u8 *pDescriptor = new u8[DESCRIPTOR_MAX];
	unsigned n = ReadDescriptor (pInterface, pDescriptor);
	CUSBFunction *pResult = 0;
	if (n)
	{
		TContents C = LookInto (pDescriptor, n);
		bm_kbd Keyboard;
		bm_mouse Mouse;
		btpad *pPad = new btpad;
		if (C.bPad)
		{
			// several kinds of reports: Circle's driver would only read the first
			if (C.nIDs > 1 && !C.bTwin && btp_parse (pPad, pDescriptor, n, v == 0x2DC8)) pResult = new CInput (pInterface, KindHID, pDescriptor, n);
		}
		else if (bm_kbd_parse (&Keyboard, pDescriptor, n)) pResult = new CInput (pInterface, KindKeyboard, pDescriptor, n);
		else if (bm_mouse_parse (&Mouse, pDescriptor, n)) pResult = new CInput (pInterface, KindMouse, pDescriptor, n);
		else if (!C.bAxes) pResult = new CInput (pInterface, KindNothing);	// media keys and the like are no controller
		delete pPad;
	}
	delete [] pDescriptor;
	return pResult;
}

void InputInitialize (void) { g_pUSBFunctionHook = InputHook; }

void InputUpdate (void) { for (CInput *p : s_pInput) if (p) p->Update (); }

bool InputMouse (int *pX, int *pY, int *pWheel, unsigned *pButtons)
{
	EnterCritical (IRQ_LEVEL);
	*pX = s_nMouseX; *pY = s_nMouseY; *pWheel = s_nMouseWheel; *pButtons = s_nMouseButtons | s_nMousePressed;
	s_nMouseX = s_nMouseY = s_nMouseWheel = 0;
	s_nMousePressed = 0;
	LeaveCritical ();
	return s_nMice != 0;
}
