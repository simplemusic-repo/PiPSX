//
// audio.cpp -- the sound of the console fills a queue; here it
// is brought to the rate of the sound device and added up.
//
#include "audio.h"
#include "../core/pipsx.h"
#include "../core/menu.h"
#include <circle/devicenameservice.h>
#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/util.h>
#include <circle/sound/hdmisoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#if RASPPI >= 4			// Circle has USB sound for the Pi 4/400 only
#include <circle/sound/usbsoundbasedevice.h>
#include <circle/usb/usbaudiostreaming.h>
#endif

static const char From[] = "audio";

#define SOURCES		12
#define QUEUE		16384		// stereo frames, power of 2
#define BLOCK		256

struct TSource
{
	volatile bool bUsed;
	unsigned nRate;
	volatile unsigned nIn, nOut;	// only the writer moves nIn, only the reader nOut
	u32 nPhase;			// 16 bits of fraction
	bool bRunning, bHeard;
	s16 Data[QUEUE][2];
};
static TSource s_Source[SOURCES];

extern "C" void *px_audio_open (int nRate)
{
	for (TSource &S : s_Source)
	{
		if (S.bUsed) continue;
		S.nRate = nRate;
		S.nIn = S.nOut = 0;
		S.nPhase = 0;
		S.bRunning = S.bHeard = false;
		DataMemBarrier ();
		S.bUsed = true;
		return &S;
	}
	return nullptr;
}

extern "C" int px_audio_fill (void *p) { TSource *S = (TSource *) p; return S ? (int) (S->nIn - S->nOut) : 0; }

extern "C" void px_audio_close (void *p) { if (p) ((TSource *) p)->bUsed = false; }

extern "C" void px_audio (void *p, const void *pBuffer, int nFrames, int)
{
	TSource *S = (TSource *) p;
	const s16 *s = (const s16 *) pBuffer;
	if (S && !S->bHeard)
		for (int i = 0; i < 2 * nFrames; i++)
			if (s[i] > 500 || s[i] < -500)
			{
				S->bHeard = true;
				px_log ("audio: source %d (%u Hz) is heard", (int) (S - s_Source), S->nRate);
				break;
			}
	if (!S || S->nIn - S->nOut + nFrames > QUEUE) return;	// nobody listens
	unsigned n = S->nIn;
	for (int i = 0; i < nFrames; i++, n++)
	{
		S->Data[n % QUEUE][0] = s[2 * i];
		S->Data[n % QUEUE][1] = s[2 * i + 1];
	}
	DataMemBarrier ();
	S->nIn = n;
}

CAudio::CAudio (void)
:	m_pInterrupt (nullptr), m_pSound (nullptr), m_pBuiltIn {nullptr, nullptr}, m_bFailed {false, false},
	m_pUSB (nullptr), m_Where (Nothing), m_nOutput (SND_AUTO), m_nRate (48000), m_nVolume (8),
	m_nTone (0), m_nTonePhase (0), m_bUSBFailed (false)
{
}

static bool HasJack (void)
{
	switch (CMachineInfo::Get ()->GetMachineModel ())
	{
	case MachineModel3B: case MachineModel3BPlus: case MachineModel3APlus: case MachineModel4B: return true;
	default: return false;
	}
}

bool CAudio::StartBuiltIn (TWhere Where)
{
	unsigned n = Where == Jack;
	if (m_bFailed[n] || (Where == Jack && !HasJack ())) return false;
	CSoundBaseDevice *&p = m_pBuiltIn[n];
	if (!p)
	{
		if (Where == Jack) p = new CPWMSoundBaseDevice (m_pInterrupt, 48000, 1024);
		else p = new CHDMISoundBaseDevice (m_pInterrupt, 48000, 384 * 4);
		p->SetWriteFormat (SoundFormatSigned16, 2);
		if (!p->AllocateQueueFrames (48000 / 10)) m_bFailed[n] = true;
	}
	if (m_bFailed[n] || !p->Start ())
	{
		CLogger::Get ()->Write (From, LogWarning, "%s does not start", n ? "jack" : "HDMI sound");
		m_bFailed[n] = true;	// not deleted: an interrupt may still be on its way
		return false;
	}
	m_pSound = p;
	m_nRate = 48000;
	m_Where = Where;
	CLogger::Get ()->Write (From, LogNotice, "sound: %s", n ? "jack" : "HDMI");
	return true;
}

// A USB card goes first if there is one, then HDMI, then the jack. Called often:
// cards come and go, and the menu can choose another output at any time.
void CAudio::Choose (unsigned nOutput)
{
	if (nOutput != m_nOutput)
	{
		m_nOutput = nOutput;
		m_bUSBFailed = false;
	}
	if (m_pUSB && !m_pUSB->IsActive ())	// unplugged, or stopped below
	{
		if (m_pSound == m_pUSB) { m_pSound = nullptr; m_Where = Nothing; }
		delete m_pUSB;
		m_pUSB = nullptr;
	}
	bool bUSB = nOutput == SND_AUTO || nOutput == SND_USB;
	bool bHDMI = nOutput == SND_AUTO || nOutput == SND_HDMI;
	bool bJack = nOutput == SND_AUTO || nOutput == SND_JACK;
	if (   (m_Where == USB && !bUSB) || (m_Where == HDMI && !bHDMI) || (m_Where == Jack && !bJack))
	{
		m_pSound->Cancel ();
		m_pSound = nullptr;
		m_Where = Nothing;
	}
	if (bUSB && m_Where != USB && !m_pUSB && StartUSB ()) return;
	if (m_Where != Nothing) return;
	if (bHDMI && StartBuiltIn (HDMI)) return;
	if (bJack) StartBuiltIn (Jack);
}

const char *CAudio::State (bool bEnglish)
{
	#define T(de, en) (bEnglish ? (en) : (de))
	switch (m_Where)
	{
	case HDMI: return T ("HDMI spielt", "HDMI plays");
	case Jack: return T ("Klinke spielt", "Headphones play");
	case USB:  return T ("USB-Soundkarte spielt", "USB sound card plays");
	default:   break;
	}
	if (m_nOutput == SND_OFF) return T ("Ton ist aus", "Sound is off");
	if (m_bUSBFailed) return T ("USB-Karte startet nicht", "USB card does not start");
	if (m_nOutput == SND_USB) return T ("keine USB-Soundkarte", "no USB sound card");
	if (m_nOutput == SND_JACK) return T ("keine Klinke", "no headphones");
	return T ("Monitor nimmt keinen Ton an", "Monitor takes no sound");
	#undef T
}

#if RASPPI >= 4

bool CAudio::StartUSB (void)
{
	CUSBAudioStreamingDevice *pCard = nullptr;
	for (unsigned i = 1; i <= 8 && !pCard; i++)
	{
		CString Name;
		Name.Format ("uaudio1-%u", i);
		CUSBAudioStreamingDevice *p =
			(CUSBAudioStreamingDevice *) CDeviceNameService::Get ()->GetDevice (Name, FALSE);
		if (!p) break;
		if (p->GetDeviceInfo ().IsOutput) pCard = p;
	}
	if (!pCard) { m_bUSBFailed = false; return false; }
	if (m_bUSBFailed) return false;

	CUSBAudioStreamingDevice::TDeviceInfo Info = pCard->GetDeviceInfo ();
	bool b48 = false, b44 = false;
	for (unsigned i = 0; i < Info.SampleRateRanges; i++)
	{
		unsigned nMin = Info.SampleRateRange[i].Min, nMax = Info.SampleRateRange[i].Max;
		if (nMin <= 48000 && 48000 <= nMax) b48 = true;
		if (nMin <= 44100 && 44100 <= nMax) b44 = true;
	}
	unsigned nRate = b48 || !b44 ? 48000 : 44100;
	CSoundBaseDevice *pSound = new CUSBSoundBaseDevice (nRate);
	pSound->SetWriteFormat (SoundFormatSigned16, 2);
	if (!pSound->AllocateQueueFrames (nRate / 10) || !pSound->Start ())
	{
		CLogger::Get ()->Write (From, LogWarning, "USB sound card does not start");
		delete pSound;
		m_bUSBFailed = true;
		return false;
	}
	// cards often start muted or very quiet
	CSoundController *pControl = pSound->GetController ();
	if (pControl)
	{
		const CSoundController::TJack Out = CSoundController::JackDefaultOut;
		const CSoundController::TChannel All = CSoundController::ChannelAll;
		if (pControl->GetControlInfo (CSoundController::ControlMute, Out, All).Supported)
			pControl->SetControl (CSoundController::ControlMute, Out, All, 0);
		CSoundController::TControlInfo V = pControl->GetControlInfo (CSoundController::ControlVolume, Out, All);
		if (V.Supported)
			pControl->SetControl (CSoundController::ControlVolume, Out, All,
					      V.RangeMax < 0 ? V.RangeMax : V.RangeMin > 0 ? V.RangeMin : 0);
	}
	if (m_pSound) m_pSound->Cancel ();	// HDMI or the jack, played until now
	m_pSound = m_pUSB = pSound;
	m_nRate = nRate;
	m_Where = USB;
	CLogger::Get ()->Write (From, LogNotice, "USB sound card plays, %u Hz", m_nRate);
	return true;
}

#else

bool CAudio::StartUSB (void) { return false; }

#endif

void CAudio::Update (unsigned nOutput)
{
	if (!m_pInterrupt) return;
	Choose (nOutput);
	if (!m_pSound) { m_nTone = 0; return; }
	while (m_pSound->GetQueueFramesAvail () < m_nRate * 30 / 1000)
	{
		static s32 Mix[BLOCK][2];
		static s16 Out[BLOCK][2];
		memset (Mix, 0, sizeof Mix);
		for (TSource &S : s_Source)
		{
			if (!S.bUsed) continue;
			unsigned nHave = S.nIn - S.nOut, nWant = S.nRate * 40 / 1000;	// a picture of the game brings 17 or 20 ms at once
			if (!S.bRunning)
			{
				if (nHave < nWant) continue;
				S.bRunning = true;
			}
			// the two clocks are never quite equal: up to 0.5 % faster or slower
			u32 nStep = (u32) (((u64) S.nRate << 16) / m_nRate);
			int nTrim = ((int) nHave - (int) nWant) * 4;
			if (nHave > 4 * nWant) { S.nOut = S.nIn - nWant; nTrim = 0; }
			if (nTrim > 328) nTrim = 328;
			if (nTrim < -328) nTrim = -328;
			nStep += nTrim;
			unsigned n = S.nOut, nIn = S.nIn;
			DataMemBarrier ();
			for (unsigned i = 0; i < BLOCK; i++)
			{
				if (nIn - n < 2) { S.bRunning = false; break; }
				const s16 *a = S.Data[n % QUEUE], *b = S.Data[(n + 1) % QUEUE];
				int f = S.nPhase >> 2;
				Mix[i][0] += a[0] + ((b[0] - a[0]) * f >> 14);
				Mix[i][1] += a[1] + ((b[1] - a[1]) * f >> 14);
				S.nPhase += nStep;
				n += S.nPhase >> 16;
				S.nPhase &= 0xFFFF;
				if ((int) (nIn - n) < 0) n = nIn;
			}
			DataMemBarrier ();
			S.nOut = n;
		}
		for (unsigned i = 0; i < BLOCK && m_nTone; i++, m_nTone--)	// 440 Hz, a triangle
		{
			m_nTonePhase = (m_nTonePhase + (440u << 16) / m_nRate) & 0xFFFF;
			int v = (int) (m_nTonePhase < 0x8000 ? m_nTonePhase : 0xFFFF - m_nTonePhase) - 0x4000;
			Mix[i][0] += v / 2;
			Mix[i][1] += v / 2;
		}
		for (unsigned i = 0; i < BLOCK; i++)
			for (unsigned c = 0; c < 2; c++)
			{
				s32 v = Mix[i][c] * (int) (m_nVolume * m_nVolume) / 64;
				Out[i][c] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
			}
		if (m_pSound->Write (Out, sizeof Out) != (int) sizeof Out) break;
	}
}
