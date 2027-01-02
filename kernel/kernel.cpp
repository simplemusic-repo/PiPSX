//
// kernel.cpp
//
#include <circle/bcmpropertytags.h>
#include "kernel.h"
#include "storage.h"
#include "threads.h"
#include "shot.h"
#include "btport.h"
#include "net/wlan.h"
extern "C" void net_files_idle (void);
#include "../core/pad.h"
#include "usbinput.h"
#include "net/update.h"
#include <fatfs/ff.h>
#include <fatfs/diskio.h>
#include "../core/pipsx.h"
#include "../core/menu.h"
#include <circle/bcm2835.h>
#include <circle/memio.h>
#include <circle/alloc.h>
#include <circle/machineinfo.h>
#include <circle/memory.h>
#include <circle/startup.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/util.h>
#include <fatfs/ff.h>

static const char From[] = "kernel";
CKernel *CKernel::s_pThis = nullptr;
#include "files.h"
void PadsUpdate (CDeviceNameService &rNames);
void GpioJoyUpdate (void);

// a message from the PC, shown by core 0
static char s_Title[128], s_Text[1024];
static volatile bool s_bMessage;
static volatile bool s_bFatal;

CKernel::CKernel (void)
:	CMultiCoreSupport (CMemorySystem::Get ()),
	m_CPUThrottle (CPUSpeedMaximum),
	m_Timer (&m_Interrupt),
	m_LogBuffer (&m_Serial),
	m_Logger (m_Options.GetLogLevel (), &m_Timer),
	m_USBHCI (&m_Interrupt, &m_Timer, TRUE),
	m_EMMC (&m_Interrupt, &m_Timer, &m_ActLED),
	m_bUSB (false),
	m_pKeyboard (nullptr)
{
	s_pThis = this;
}

void CKernel::Message (const char *pTitle, const char *pText)
{
	m_Logger.Write (From, LogNotice, "%s: %s", pTitle, pText);
	m_Display.Text (pTitle, pText);
}

// start and errors can be read on the screen, without a serial cable
void CKernel::ShowLog (const char *pTitle)
{
	static char Text[2048];
	m_LogBuffer.GetTail (Text, sizeof Text, 18);
	m_Display.Text (pTitle, Text);
}

void CKernel::Panic (void)
{
	s_pThis->ShowLog (options.language ? "PiPSX v" PX_VERSION " - ERROR, please take a photo of this screen" : "PiPSX v" PX_VERSION " - FEHLER, bitte diesen Bildschirm fotografieren");
}

boolean CKernel::Initialize (void)
{
	m_Serial.Initialize (115200);
	if (!m_Logger.Initialize (&m_LogBuffer)) return FALSE;
	if (!m_Interrupt.Initialize ()) return FALSE;
	if (!m_Timer.Initialize ()) return FALSE;
	m_Logger.Write (From, LogNotice, "PiPSX v" PX_VERSION ", built " __DATE__ " " __TIME__ ", %s",
			CMachineInfo::Get ()->GetMachineName ());
	m_Logger.Write (From, LogNotice, "memory %lu MB, free %lu MB", CMemorySystem::Get ()->GetMemSize () / 0x100000, CMemorySystem::Get ()->GetHeapFreeSpace (HEAP_ANY) / 0x100000);
	if (!m_Display.Initialize ())
	{
		m_Logger.Write (From, LogError, "no screen");
		m_ActLED.Blink (1000);
		return FALSE;
	}
	m_Logger.RegisterPanicHandler (Panic);
	m_Display.Splash ();
	m_Timer.RegisterPeriodicHandler ([] (void) { s_pThis->m_Display.Blink (); });
	return TRUE;
}

// ---------------- what the core asks for ----------------

extern "C" void px_log (const char *pFormat, ...)
{
	va_list Args;
	va_start (Args, pFormat);
	CString Text;
	Text.FormatV (pFormat, Args);
	va_end (Args);
	CLogger::Get ()->Write ("pc", LogNotice, "%s", (const char *) Text);
}

extern "C" void px_message (int nFatal, const char *pTitle, const char *pText)
{
	while (s_bMessage) px_yield ();
	strncpy (s_Title, pTitle, sizeof s_Title - 1);
	strncpy (s_Text, pText, sizeof s_Text - 1);
	if (nFatal) s_bFatal = true;
	DataSyncBarrier ();
	s_bMessage = true;
}

void FilesFlushLog (void) { CKernel::Get ()->FlushLog (); }

extern "C" void *px_malloc (size_t n)
{
	if (n >= 0x100000) CLogger::Get ()->Write (From, LogDebug, "memory: %lu KB of %lu KB", n / 1024, CMemorySystem::Get ()->GetHeapFreeSpace (HEAP_ANY) / 1024);
	void *p = n > 0x100000 ? CMemorySystem::HeapAllocate (n, HEAP_ANY) : malloc (n);
	if (!p) CLogger::Get ()->Write (From, LogError, "out of memory (%lu)", n);
	return p;
}

extern "C" void px_mfree (void *p) { free (p); }

// ---------------- keyboard and mouse ----------------

// USB usage -> scan code set 1, 0x100: with E0
static const u16 s_Scan[0x66] =
{
	0, 0, 0, 0, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26,	// A..L
	0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,	// M..Z
	0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,				// 1..0
	0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29,	// Enter..`
	0x33, 0x34, 0x35, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44,	// ,..F10
	0x57, 0x58, 0x137, 0x46, 0x145, 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151,		// F11..PgDn
	0x14D, 0x14B, 0x150, 0x148, 0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C,			// Right..Enter
	0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53, 0x56, 0x15D		// 1..Menu
};
static const u16 s_Modifier[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

struct TKey { u16 nScan; bool bDown; };
static TKey s_Keys[128];
static volatile unsigned s_nKeyIn, s_nKeyOut;

static void PushKey (u16 nScan, bool bDown)
{
	unsigned n = (s_nKeyIn + 1) % 128;
	if (nScan == 0 || n == s_nKeyOut) return;
	s_Keys[s_nKeyIn] = { nScan, bDown };
	DataMemBarrier ();
	s_nKeyIn = n;
}

static bool Contains (const u8 *p, u8 c)
{
	for (unsigned i = 0; i < 6; i++) if (p[i] == c) return true;
	return false;
}

void InputKeys (TInputKeys *pLast, u8 ucModifiers, const u8 *pKeys)
{
	for (unsigned i = 0; i < 8; i++)
		if ((ucModifiers ^ pLast->ucModifiers) >> i & 1) PushKey (s_Modifier[i], ucModifiers >> i & 1);
	pLast->ucModifiers = ucModifiers;
	if (pKeys[0] >= 1 && pKeys[0] <= 3) return;		// too many keys: no information
	for (u8 c : pLast->Keys) if (c >= 4 && c < 0x66 && !Contains (pKeys, c)) PushKey (s_Scan[c], false);
	for (unsigned i = 0; i < 6; i++)
		if (pKeys[i] >= 4 && pKeys[i] < 0x66 && !Contains (pLast->Keys, pKeys[i])) PushKey (s_Scan[pKeys[i]], true);
	memcpy (pLast->Keys, pKeys, 6);
}

// a keyboard that Circle's own driver took (usbinput.cpp has the others)
void CKernel::KeyStatus (unsigned char ucModifiers, const unsigned char RawKeys[6])
{
	static TInputKeys s_Last;
	InputKeys (&s_Last, ucModifiers, RawKeys);
}

void CKernel::KeyboardRemoved (CDevice *, void *)
{
	static const u8 None[6] = { 0 };
	s_pThis->m_pKeyboard = nullptr;
	KeyStatus (0, None);
}

void CKernel::UpdateInput (void)
{
	if (!m_bUSB) return;
	m_USBHCI.UpdatePlugAndPlay ();
	if (!m_pKeyboard)
	{
		CUSBKeyboardDevice *p = (CUSBKeyboardDevice *) m_DeviceNameService.GetDevice ("ukbd1", FALSE);
		if (p)
		{
			m_pKeyboard = p;
			p->RegisterRemovedHandler (KeyboardRemoved);
			p->RegisterKeyStatusHandlerRaw (KeyStatus);
			m_Logger.Write (From, LogNotice, "keyboard found");
		}
	}
	PadsUpdate (m_DeviceNameService);
	InputUpdate ();
	int nMouseX, nMouseY, nWheel;
	unsigned nButtons;
	bool bMouse = InputMouse (&nMouseX, &nMouseY, &nWheel, &nButtons);
	menu_mouse (bMouse, nMouseX, nMouseY, nWheel, nButtons);
	GpioJoyUpdate ();
	static unsigned nRepeat, nRepeatAt;
	while (s_nKeyOut != s_nKeyIn)
	{
		TKey K = s_Keys[s_nKeyOut];
		DataMemBarrier ();
		s_nKeyOut = (s_nKeyOut + 1) % 128;
		if (K.nScan == 0x137) { if (K.bDown && !menu_is_open ()) ShotTake (m_Display); continue; }	// Print
		menu_key (K.bDown, K.nScan);
		if (K.bDown) { nRepeat = K.nScan; nRepeatAt = CTimer::GetClockTicks () + 400000; }
		else if (K.nScan == nRepeat) nRepeat = 0;
	}
	if ((nRepeat >= 0x147 || nRepeat == 0x0E) && menu_is_open () && (int) (CTimer::GetClockTicks () - nRepeatAt) >= 0)
	{
		nRepeatAt = CTimer::GetClockTicks () + 60000;
		menu_key (1, nRepeat);
	}
}

// ---------------- start ----------------

void CKernel::Run (unsigned nCore) { ThreadsRun (nCore); }

void CKernel::Info (char *pText, unsigned nSize)
{
	CString Text;
	Text.Format ("%s, %u MHz, %u C", CMachineInfo::Get ()->GetMachineName (),
		     m_CPUThrottle.GetClockRate () / 1000000, m_CPUThrottle.GetTemperature ());
	const char *p = Text;
	if (strncmp (p, "Raspberry ", 10) == 0) p += 10;
	strncpy (pText, p, nSize - 1);
	pText[nSize - 1] = 0;
}

// The monitor takes the rate of the game as soon as that has settled. While a new
// rate waits, the monitor stays black: a game starts only once the monitor runs at its rate.
void CKernel::FollowRate (void)
{
	static unsigned s_nSeen, s_nSet, s_nNow, s_nLast, s_nSince, s_nHeld;
	static bool s_bNever, s_bFirst = true;
	unsigned t = m_Timer.GetClockTicks ();
	if (s_bNever || t - s_nLast < 20000) return;		// every 20 ms
	s_nLast = t;
	m_Display.Measure ();					// also for drawing (CDisplayPC::WaitShown)
	if (menu_is_open ()) { s_nHeld = 0; m_Display.Hold (false); return; }
	unsigned nRate = options.follow ? psx_rate () : 0;
	if (nRate && !m_Display.CanShow (nRate)) nRate = 0;
	if (nRate != s_nSeen) { s_nSeen = nRate; s_nSince = t; }
	if (nRate == s_nSet) { if (s_nHeld) { s_nHeld = 0; m_Display.Hold (false); } return; }
	// what the monitor would run at; it is never faster than at the start
	unsigned nBase = m_Display.BaseRate (), nWant = !nRate || nRate >= nBase ? nBase : nRate;
	bool bChange = !s_bFirst && s_nNow > 1 && (nWant + nWant / 100 < s_nNow || nWant > s_nNow + s_nNow / 100);
	if (bChange && !s_nHeld) { s_nHeld = t | 1; m_Display.Hold (true); }
	if (s_nHeld && t - s_nHeld > 3000000) { s_nHeld = 0; m_Display.Hold (false); }	// never settles: show it
	if (t - s_nSince < (s_bFirst ? 1500000u : 300000u)) return;
	s_bFirst = false;
	unsigned nNew = m_Display.Follow (nRate);
	if (s_nHeld) { s_nHeld = 0; m_Display.Hold (false); }
	if (!nNew) { s_bNever = true; return; }
	s_nSet = nRate;
	s_nNow = nNew;
	// no question: a monitor that does not take it is what "follow the PC" in the menu is there for
}

void CKernel::RestartPi (void)
{
	bm_wlan_sign_off ();			// the router would keep the connection for minutes
	FilesSync ();
	m_LogBuffer.Flush ();
	StorageClose ();
	reboot ();
}

// Like Linux: a watchdog reset into the firmware's halt partition (63).
void CKernel::PowerOff (void)
{
	bm_wlan_sign_off ();
	FilesSync ();
	m_LogBuffer.Flush ();
	StorageClose ();
	m_ActLED.Off ();
	PeripheralEntry ();
	write32 (ARM_PM_RSTS, (read32 (ARM_PM_RSTS) & ARM_PM_RSTS_PART_CLEAR) | ARM_PM_PASSWD | 0x555);
	write32 (ARM_PM_WDOG, ARM_PM_PASSWD | 10);
	write32 (ARM_PM_RSTC, (read32 (ARM_PM_RSTC) & ARM_PM_RSTC_CLEAR) | ARM_PM_PASSWD | ARM_PM_RSTC_REBOOT);
	for (;;) asm volatile ("wfi");
}

extern "C" void menu_info (char *pText, unsigned nSize) { CKernel::Get ()->Info (pText, nSize); }
extern "C" const char *menu_sound (void) { return CKernel::Get ()->Audio ().State (options.language); }
extern "C" void menu_action (int nAction)
{
	if (nAction == ACT_TONE) CKernel::Get ()->Audio ().TestTone ();
	else if (nAction == ACT_RESTART_PI) CKernel::Get ()->RestartPi ();
	else CKernel::Get ()->PowerOff ();
}

void CKernel::ShowMenu (void)
{
	static u32 Pixels[MENU_W * MENU_H_];
	menu_draw (Pixels);
	m_Display.Show (Pixels, MENU_W, MENU_H_);
}

// ---------------- for net/update.c ----------------

// the game stands still, the menu is open: what it wrote goes to the card first
extern "C" int bm_upd_drives_quiet (int bFirst) { if (!bFirst) FilesSync (); return !bFirst; }
extern "C" void bm_upd_restart (void) { CKernel::Get ()->RestartPi (); }
extern "C" void bm_upd_say_restart (void) { menu_say (options.language ? "The update is finished. Please restart the Pi." : "Das Update ist fertig. Bitte den Pi neu starten."); }
extern "C" void bm_upd_show (void) { if (menu_is_open () && menu_dirty ()) CKernel::Get ()->ShowMenu (); }	// in the middle of long work

// sectors of the card, the same way as those of FatFs: its cache stays right
extern "C" int bm_sd_read (u32 nSector, u32 nCount, void *p) { return disk_read (0, (BYTE *) p, nSector, nCount) == RES_OK ? 0 : -1; }
extern "C" int bm_sd_write (u32 nSector, u32 nCount, const void *p) { return disk_write (0, (const BYTE *) p, nSector, nCount) == RES_OK ? 0 : -1; }

void CKernel::MainLoop (void)
{
	TStorageProgress *pProgress = [] (const char *pText) { s_pThis->m_Display.Status (pText); };
	if (!m_EMMC.Initialize () || !StorageInit (&m_EMMC, m_EMMC.GetSize (), pProgress))
	{
		Message ("Error / Fehler", "The SD card cannot be used.\nWrite the image again or try another card.\n\n"
			 "Die SD-Karte läßt sich nicht benutzen.\nBitte das Image neu schreiben oder\neine andere Karte versuchen.");
		return;
	}
	m_LogBuffer.EnableFile ();
	m_Logger.Write (From, LogNotice, "starting USB");
	m_bUSB = strcmp (m_Options.GetAppOptionString ("usb", "on"), "off") != 0;	// off: for QEMU
	InputInitialize ();
	if (m_bUSB && !m_USBHCI.Initialize ()) m_Logger.Write (From, LogError, "USB does not start");
	m_LogBuffer.Flush ();
	ThreadsStart ();
	options_load ();			// sys/pipsx.ini
	if (strcmp (m_Options.GetSoundDevice (), "none") != 0) m_Audio.Init (&m_Interrupt);
	px_thread (psx_main, nullptr, PSX_CORE, "psx");
	px_thread (FilesThread, nullptr, 3, "files");
	if (!CMultiCoreSupport::Initialize ())
	{
		Message ("Error / Fehler", "The processor cores do not start.\nDie Prozessorkerne starten nicht.");
		return;
	}

	unsigned nLast = m_Timer.GetTicks (), nSeconds = 0;
	bool bBluetooth = strcmp (m_Options.GetAppOptionString ("bluetooth", "on"), "off") != 0;	// off: for QEMU
	bool bWLAN = strcmp (m_Options.GetAppOptionString ("wlan", "on"), "off") != 0;
	bool bFollow = strcmp (m_Options.GetAppOptionString ("follow", "on"), "off") != 0;
	bool bMenu = false;
	unsigned nTurn = m_Timer.GetClockTicks (), nLongest = 0;
	for (;;)
	{
		unsigned nNow = m_Timer.GetClockTicks ();
		if (nNow - nTurn > nLongest) nLongest = nNow - nTurn;
		nTurn = nNow;
		UpdateInput ();
		if (bBluetooth) bt_service (options.bluetooth);
		menu_pads ();
		if (bWLAN) bm_net_service ();
		bm_upd_service ();
		m_Audio.SetVolume (options.volume);
		m_Display.SetShape (options.shape, options.border);
		m_Display.SetFilter (options.filter);
		m_Audio.Update (options.sound);
		bool bDirty = menu_dirty ();
		if (menu_is_open ())
		{
			if (!bMenu) m_Display.SetCorner ("");
			if (bDirty || !bMenu) ShowMenu ();
			bMenu = true;
		}
		else
		{
			if (bMenu) { bMenu = false; m_Display.Redraw (); }
			if (!s_bMessage && !s_bFatal) m_Display.Update ();
		}
		if (bFollow) FollowRate ();
		m_Display.Watch ();
		if (s_bMessage)
		{
			Message (s_Title, s_Text);
			s_bMessage = false;
			if (!s_bFatal) m_Timer.MsDelay (3000);
		}
		if (m_Timer.GetTicks () - nLast >= HZ)
		{
			nLast += HZ;
			m_CPUThrottle.Update ();
			int nSpeed = psx_speed ();
			if (!bMenu)
			{
				CString Speed;
				if (options.speed && nSpeed >= 0)
					Speed.Format ("%d%%  %d fps\nCPU  %3d%%\nGPU  %3d%%\nSPU  %3d%%\n%u C", nSpeed, psx_fps (),
						      px_busy (1), px_busy (2), px_busy (3), m_CPUThrottle.GetTemperature ());
				if (ShotMessage ()[0]) Speed = ShotMessage ();
				m_Display.SetCorner (Speed);
			}
			if (++nSeconds % 2 == 0) net_files_idle ();
			static bool s_bWasMenu;
			unsigned nMissed = 0, nBehind = 0;
			if (bMenu || nSeconds % 10 == 0 || s_bWasMenu) nBehind = m_Display.Behind (&nMissed);
			s_bWasMenu = bMenu;
			if (bMenu) nLongest = 0;
			if (nSpeed >= 0 && !bMenu && nSeconds % 10 == 0)
			{
				m_Logger.Write (From, LogNotice, "speed %d %%, %d fps, cores %d %d %d %%, %u MHz, %u C%s, longest: console %u ms, core 0 %u ms; pictures %u ms late at most, %u missed; %s", nSpeed, psx_fps (),
						px_busy (1), px_busy (2), px_busy (3),
						m_CPUThrottle.GetClockRate () / 1000000, m_CPUThrottle.GetTemperature (), psx_corners (), psx_longest () / 1000, nLongest / 1000, nBehind / 1000, nMissed, psx_pauses ());
				CBcmPropertyTags Tags;			// too little power makes monitors flicker, too
				TPropertyTagSimple Power;
				Power.nValue = 0xFFFF;			// and forget what was
				static u32 s_nPower;
				static u32 s_nCore;
				TPropertyTagClockRate Clock;
				Clock.nClockId = CLOCK_ID_CORE;
				if (Tags.GetTag (PROPTAG_GET_CLOCK_RATE, &Clock, sizeof Clock, 4) && Clock.nRate / 1000000 != s_nCore)
				{
					s_nCore = Clock.nRate / 1000000;
					m_Logger.Write (From, LogNotice, "graphics clock %u MHz", s_nCore);
				}
				if (Tags.GetTag (PROPTAG_GET_THROTTLED, &Power, sizeof Power, 4) && Power.nValue != s_nPower)
				{
					s_nPower = Power.nValue;
					m_Logger.Write (From, LogNotice, "power supply: %s (%05x)", s_nPower & 0x10001 ? "voltage too low" : s_nPower ? "processor slowed down" : "fine", s_nPower);
				}
				if (FilesLoading ()) m_Logger.Write (From, LogNotice, "%d MB of the game are in memory", FilesLoading () - 1);
				nLongest = 0;
			}
		}
	}
}
