//
// display.cpp
//
#include "display.h"
#include "../core/pipsx.h"
#include "../core/menu.h"
#include "../core/menufont.h"
#include "../core/menu.h"
#include "../core/hdmi.h"
#include <circle/bcmpropertytags.h>
#include <arm_neon.h>
#include <circle/alloc.h>
#include <circle/koptions.h>
#include <circle/font.h>
#include <circle/logger.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/util.h>
#include <circle/memio.h>
#include <circle/bcm2835.h>

#define MAXW	2048
#define MAXH	1200
#define CORNER_W	12		// characters in the corner
#define CORNER_H	5

// pictures go from the PC to the screen over three buffers: one is written,
// one is shown, the third holds the newest finished one
struct TPicture { unsigned w, h, lines, nTime; u32 Pixels[MAXW * MAXH]; };
static TPicture *s_Picture[3];
static unsigned s_nWrite = 0, s_nRead = 1;
static volatile unsigned s_nMissed;		// pictures that were never shown
static volatile unsigned s_nReady = 2;		// bit 2: not shown yet
static u32 s_Line[2][1920 + 16] __attribute__ ((aligned (64)));
static u16 s_Left[1920];
static u8 s_Mix[1920];

extern "C" void px_picture (const u32 *pPixels, unsigned nPitch, unsigned w, unsigned h)
{
	TPicture *p = s_Picture[s_nWrite];
	if (w > MAXW) w = MAXW;
	if (h > MAXH) h = MAXH;
	p->w = w;
	p->h = h;
	p->lines = px_lines;
	p->nTime = CTimer::GetClockTicks ();
	for (unsigned y = 0; y < h; y++) memcpy (p->Pixels + y * w, pPixels + y * nPitch, w * 4);
	unsigned nOld = __atomic_exchange_n (&s_nReady, s_nWrite | 4, __ATOMIC_ACQ_REL);
	if (nOld & 4) s_nMissed = s_nMissed + 1;
	s_nWrite = nOld & 3;
}

static unsigned GetEDID (u8 *pBuffer)
{
	unsigned n = 0;
	for (; n < 2 && (n == 0 || pBuffer[126]); n++)
	{
		CBcmPropertyTags Tags;
		TPropertyTagEDIDBlock EDID;
		EDID.nBlockNumber = EDID_FIRST_BLOCK + n;
		if (   !Tags.GetTag (PROPTAG_GET_EDID_BLOCK, &EDID, sizeof EDID, 4)
		    || EDID.nStatus != EDID_STATUS_SUCCESS) break;
		memcpy (pBuffer + 128 * n, EDID.Block, 128);
		if (pBuffer[0] != 0 || pBuffer[1] != 0xFF || pBuffer[7] != 0) return 0;
	}
	return n;
}

// form of the panel: the monitor's own resolution, else its size in cm
static bool GetPanel (const u8 *b, unsigned *pWidth, unsigned *pHeight)
{
	unsigned w = b[56] | (b[58] & 0xF0) << 4, h = b[59] | (b[61] & 0xF0) << 4;
	if ((b[54] | b[55]) == 0 || w == 0 || h == 0) { w = b[21]; h = b[22]; }
	if (w == 0 || h == 0 || w > 4 * h || h > 4 * w) return false;
	*pWidth = w;
	*pHeight = h;
	return true;
}

CDisplayPC::CDisplayPC (void)
:	m_nShown (0), m_nMaxUs (0), m_bSplash (false), m_bHold (false), m_nBlink (0), m_nCornerOld (0), m_pFrameBuffer (nullptr), m_nWidth (0), m_nHeight (0),
	m_nPicWidth (0), m_nPicHeight (0), m_nPanelWidth (0), m_nPanelHeight (0), m_nShape (~0u), m_nBorder (0), m_nSignalWidth (0), m_nSignalHeight (0), m_nBlocks (0), m_nPage (0), m_nPages (0), m_nBaseRate (0), m_nBaseGap (0), m_nLineLength (0), m_nFlipTicks (0), m_nFlipLine (0)
{
	m_Corner[0] = m_Status[0] = 0;
}

bool CDisplayPC::Initialize (void)
{
	for (TPicture *&p : s_Picture) { p = (TPicture *) malloc (sizeof (TPicture)); p->w = p->h = 0; }
	unsigned w = 1280, h = 720;
	{
		CBcmFrameBuffer Probe (0, 0, 32);	// 0: what the monitor runs at
		if (Probe.GetWidth () && Probe.GetHeight ()) { w = Probe.GetWidth (); h = Probe.GetHeight (); }
	}
	m_nWidth = w;
	m_nHeight = h;
	while (m_nWidth > 1920 || m_nHeight > 1200) { m_nWidth /= 2; m_nHeight /= 2; }	// the GPU does the rest
	m_nWidth &= ~3u;
	m_nHeight &= ~1u;
#if RASPPI == 3
	// a slower processor: up to 1366 points wide, the GPU enlarges it to the whole screen
	if (m_nWidth > 1366) { m_nWidth = m_nWidth * 2 / 3 & ~3u; m_nHeight = m_nHeight * 2 / 3 & ~1u; }
#endif
	const bool bOnePage = CKernelOptions::Get ()->GetAppOptionDecimal ("onepage", 0) == 1;	// QEMU shows the first page only
	if (bOnePage) m_nBaseRate = 1;				// and has no picture unit to ask
	// the GPU may have too little memory for this: then smaller
	bool bOK = false;
	for (unsigned nTry = 0; nTry < 9 && !bOK; nTry++)
	{
		if (nTry == 3) { m_nWidth = m_nWidth * 2 / 3 & ~3u; m_nHeight = m_nHeight * 2 / 3 & ~1u; }
		if (nTry == 6) { m_nWidth = 640; m_nHeight = 480; }
		// DOS draws 70 pictures a second: at 50 Hz two of them can wait for
		// the monitor while a third one is still shown
		m_nPages = bOnePage ? 1 : 4 - nTry % 3;
		m_pFrameBuffer = new CBcmFrameBuffer (m_nWidth, m_nHeight, 32, m_nWidth, m_nHeight * m_nPages);
		bOK =    m_pFrameBuffer->Initialize ()
		      && m_pFrameBuffer->GetWidth () == m_nWidth && m_pFrameBuffer->GetHeight () == m_nHeight
		      && m_pFrameBuffer->GetPitch () >= m_nWidth * 4
		      && m_pFrameBuffer->GetSize () >= m_pFrameBuffer->GetPitch () * m_nHeight * m_nPages;
		if (bOK) break;
		CLogger::Get ()->Write ("display", LogWarning, "no memory for %ux%u, %u pages", m_nWidth, m_nHeight, m_nPages);
		delete m_pFrameBuffer;
		m_pFrameBuffer = nullptr;
	}
	if (!bOK) return false;
	m_nSignalWidth = w;
	m_nSignalHeight = h;
	m_nBlocks = GetEDID (m_EDID);
	if (m_nBlocks) GetPanel (m_EDID, &m_nPanelWidth, &m_nPanelHeight);
	CLogger::Get ()->Write ("display", LogNotice, "signal %ux%u, panel %ux%u, screen %ux%u x %u", w, h,
				m_nPanelWidth, m_nPanelHeight, m_nWidth, m_nHeight, m_nPages);
	SetShape (SHAPE_AUTO, 0);
	return true;
}

int CDisplayPC::RateLines (int nRate, char *pText, unsigned nSize) const
{
	return hdmi_lines (m_EDID, m_nBlocks, m_nSignalWidth, m_nSignalHeight, nRate, pText, nSize);
}

// maker, model and serial number
unsigned CDisplayPC::MonitorId (void) const
{
	if (!m_nBlocks) return 0;
	u32 n = 0;
	for (unsigned i = 8; i < 18; i++) n = n * 31 + m_EDID[i];
	return (n ^ n >> 16) & 0xFFFF ?: 1;
}

u32 *CDisplayPC::CopyPicture (unsigned *pWidth, unsigned *pHeight) const
{
	const TPicture *p = s_Picture[s_nRead];
	if (!m_nShown || !p->w || !p->h) return nullptr;
	u32 *pCopy = (u32 *) malloc ((size_t) p->w * p->h * 4);
	if (pCopy) memcpy (pCopy, p->Pixels, (size_t) p->w * p->h * 4);
	*pWidth = p->w;
	*pHeight = p->h;
	return pCopy;
}

// ---------------- the rate of the monitor while it runs (Pi 4) ----------------

// The first HDMI socket; names as in Linux, vc4_regs.h and vc4_hdmi_regs.h. Its
// registers must not be read while its clocks stand still: so only when the
// picture unit is seen moving.
#define HVS_DISPSTAT1	(ARM_IO_BASE + 0x400058)	// bits 0-11: the line
#if RASPPI == 4
#define PV_HORZB	(ARM_IO_BASE + 0x20A010)	// front gap, width; both in clocks
#define HDMI_HORZA	(ARM_IO_BASE + 0xF007E4)	// front gap 16-28, width 0-12
#define HDMI_HORZB	(ARM_IO_BASE + 0xF007E8)	// back gap 16-27, sync 0-11
#define HDMI_PKT_CONFIG	(ARM_IO_BASE + 0xF007BC)
#define HDMI_PKT_STATUS	(ARM_IO_BASE + 0xF007C4)
#define HDMI_AVI	(ARM_IO_BASE + 0xF01B48)	// which TV mode it is
#endif

// in thousandths of Hz, over some pictures; 0: there is no picture
static unsigned MeasureRate (unsigned nPictures)
{
	u64 nStart = CTimer::GetClockTicks64 (), nFirst = 0;
	u32 nLast = read32 (HVS_DISPSTAT1) & 0xFFF;
	for (unsigned n = 0;;)
	{
		u64 nNow = CTimer::GetClockTicks64 ();
		u32 nLine = read32 (HVS_DISPSTAT1) & 0xFFF;
		if (nLine + 100 < nLast)			// a new picture
		{
			if (!n++) nFirst = nNow;
			else if (n > nPictures) return (u64) nPictures * 1000000000 / (nNow - nFirst);
		}
		nLast = nLine;
		if (nNow - nStart > (nPictures + 2) * 45000) return 0;
	}
}

// The monitor takes a new page at the start of a picture. With two pages the
// next drawing goes into the one it may still be showing: first wait until it
// has started a picture since the page was changed (its line counter went
// back), at most 25 ms.
void CDisplayPC::WaitShown (void)
{
	if (!m_nFlipTicks || m_nBaseRate < 20000) return;	// the counter is only read once it has been seen moving (Follow ())
	u32 nLast = m_nFlipLine;
	while (CTimer::GetClockTicks () - m_nFlipTicks < 25000)
	{
		u32 nLine = read32 (HVS_DISPSTAT1) & 0xFFF;
		if (nLine < nLast) break;
		nLast = nLine;
	}
	m_nFlipTicks = 0;
}

// the same without waiting: core 0 has other things to do meanwhile
bool CDisplayPC::IsShown (void)
{
	if (!m_nFlipTicks || m_nBaseRate < 20000) return true;
	u32 nLine = read32 (HVS_DISPSTAT1) & 0xFFF;
	bool bShown = nLine < m_nFlipLine || CTimer::GetClockTicks () - m_nFlipTicks >= 21000;	// longer than a picture at 48 Hz
	m_nFlipLine = nLine;
	if (bShown) m_nFlipTicks = 0;
	return bShown;
}

// For the log: does the picture unit itself lose pictures? Underrun: the memory was too
// busy, the rest of a picture stays black. Pictures missing: the signal stopped.
#define HVS_DISPSTAT	(ARM_IO_BASE + 0x400004)
#define HVS_UNDERRUN	(1u << 17)				// of channel 1, vc4_regs.h; stays until written
void CDisplayPC::Watch (void)
{
	static unsigned s_nLast, s_nSecond, s_nCount, s_nUnder, s_nTold, s_nFrame;
	static bool s_bStarted;
	unsigned t = CTimer::GetClockTicks ();
	if (m_nBaseRate < 20000 || t - s_nLast < 4000) return;
	unsigned nGap = t - s_nLast;
	s_nLast = t;
	unsigned nFrame = read32 (HVS_DISPSTAT1) >> (RASPPI == 3 ? 12 : 14) & 63;	// counts the pictures
	if (read32 (HVS_DISPSTAT) & HVS_UNDERRUN) { write32 (HVS_DISPSTAT, HVS_UNDERRUN); if (s_bStarted) s_nUnder++; }
	if (!s_bStarted || nGap > 500000) { s_bStarted = true; s_nFrame = nFrame; s_nCount = 0; s_nSecond = t; return; }
	s_nCount += (nFrame - s_nFrame) & 63;
	s_nFrame = nFrame;
	if (t - s_nSecond < 1000000) return;
	unsigned nWant = (u64) m_nBaseRate * (t - s_nSecond) / 1000000000;
	if ((s_nUnder || (s_nCount && (s_nCount + 2 < nWant || s_nCount > nWant + 3))) && s_nTold < 60)
	{
		s_nTold++;
		CLogger::Get ()->Write ("display", LogNotice, "monitor: %u pictures instead of %u, %u underruns", s_nCount, nWant, s_nUnder);
	}
	s_nCount = s_nUnder = 0;
	s_nSecond = t;
}

void CDisplayPC::Flipped (void)
{
	if (m_nBaseRate < 20000) return;
	m_nFlipLine = read32 (HVS_DISPSTAT1) & 0xFFF;
	m_nFlipTicks = CTimer::GetClockTicks () | 1;
}

void CDisplayPC::Measure (void)
{
	if (m_nBaseRate) return;
	m_nBaseRate = MeasureRate (12);
	if (!m_nBaseRate) { m_nBaseRate = 1; CLogger::Get ()->Write ("display", LogNotice, "rate not measured"); }
	CLogger::Get ()->Write ("display", LogNotice, "monitor at %u.%03u Hz", m_nBaseRate / 1000, m_nBaseRate % 1000);
}

#if RASPPI == 4

unsigned CDisplayPC::Follow (unsigned nRate)
{
	Measure ();
	if (m_nBaseRate < 20000 || !MeasureRate (1)) return 0;
	PeripheralEntry ();
	u32 nPV = read32 (PV_HORZB), nA = read32 (HDMI_HORZA), nB = read32 (HDMI_HORZB);
	unsigned w = nA & 0x1FFF, nGap = nA >> 16 & 0x1FFF, nPerClock = nPV & 0xFFFF ? w / (nPV & 0xFFFF) : 0;
	if (   w != m_nSignalWidth || (nPerClock != 1 && nPerClock != 2)
	    || (nPV & 0xFFFF) * nPerClock != w || (nPV >> 16) * nPerClock != nGap)
	{
		CLogger::Get ()->Write ("display", LogNotice, "rate stays: PV %08x, HDMI %08x %08x", nPV, nA, nB);
		return 0;
	}
	if (!m_nLineLength) { m_nBaseGap = nGap; m_nLineLength = w + nGap + (nB & 0xFFF) + (nB >> 16 & 0xFFF); }

	// a TV wants one of its own modes
	u32 nAVI[3] = { read32 (HDMI_AVI), read32 (HDMI_AVI + 4), read32 (HDMI_AVI + 8) };
	unsigned nMode = (nAVI[0] & 0xFF) == 0x82 ? nAVI[2] & 0x7F : 0, nNewMode = 0;
	bool bBase = !nRate || nRate + nRate / 5000 >= m_nBaseRate;
	if (nMode)
	{
		if (nMode != 16 && nMode != 31 && nMode != 4 && nMode != 19) return 0;
		bool b1080 = nMode == 16 || nMode == 31;
		if (m_nBaseRate > 59000) nNewMode = !bBase && nRate < 55000 ? (b1080 ? 31 : 19) : (b1080 ? 16 : 4);
		else nNewMode = nMode;
		bBase = m_nBaseRate < 59000 || nNewMode == 16 || nNewMode == 4;
		nRate = (u64) m_nBaseRate * 5 / 6;
	}
	unsigned nNew = m_nBaseGap;
	if (!bBase) nNew = (m_nBaseGap + (unsigned) (((u64) m_nLineLength * m_nBaseRate + nRate / 2) / nRate) - m_nLineLength + 2) & ~3u;
	if (nNew > 8000) return 0;
	unsigned nExpected = (u64) m_nBaseRate * m_nLineLength / (m_nLineLength + nNew - m_nBaseGap);
	if (nNew != nGap)
	{
		write32 (PV_HORZB, (nNew / nPerClock) << 16 | (nPV & 0xFFFF));
		write32 (HDMI_HORZA, (nA & ~(0x1FFFu << 16)) | nNew << 16);
		if (nMode != nNewMode)
		{
			u32 nConfig = read32 (HDMI_PKT_CONFIG);
			write32 (HDMI_PKT_CONFIG, nConfig & ~4u);
			u64 nEnd = CTimer::GetClockTicks64 () + 50000;
			while (read32 (HDMI_PKT_STATUS) & 4 && CTimer::GetClockTicks64 () < nEnd) ;
			write32 (HDMI_AVI + 4, (nAVI[1] & ~0xFFu) | ((nAVI[1] + nMode - nNewMode) & 0xFF));
			write32 (HDMI_AVI + 8, (nAVI[2] & ~0x7Fu) | nNewMode);
			write32 (HDMI_PKT_CONFIG, nConfig | 4);
		}
		PeripheralExit ();
		CTimer::SimpleMsDelay (40);
		unsigned nIs = MeasureRate (4);
		CLogger::Get ()->Write ("display", LogNotice, "monitor now at %u.%03u Hz (expected %u.%03u), gap %u -> %u, mode %u",
					nIs / 1000, nIs % 1000, nExpected / 1000, nExpected % 1000, nGap, nNew, nNewMode);
		if (nIs < nExpected - nExpected / 100 || nIs > nExpected + nExpected / 100)
		{
			write32 (PV_HORZB, (m_nBaseGap / nPerClock) << 16 | (nPV & 0xFFFF));
			write32 (HDMI_HORZA, (nA & ~(0x1FFFu << 16)) | m_nBaseGap << 16);
			m_nBaseRate = 1;			// not again
			return 0;
		}
	}
	return nExpected;
}

#else

unsigned CDisplayPC::Follow (unsigned nRate) { return 0; }

#endif

bool CDisplayPC::CanShow (unsigned nRate) const
{
	int nLines;
	unsigned nLowest = hdmi_lowest (m_EDID, m_nBlocks, &nLines) * 1000;
	return nRate + 700 >= nLowest && nRate >= 47000
	       && (u64) (m_nSignalHeight + m_nSignalHeight / 30) * nRate / 1000 >= (unsigned) (nLines - 1) * 1000;
}

static unsigned s_nMapW;

// The PC always made a 4:3 picture. Many 4:3 and 5:4 monitors get a 16:9 signal
// and squeeze it on their glass (or the other way round): so count in the form
// of the glass, not in pixels.
void CDisplayPC::SetShape (unsigned nShape, unsigned nBorder)
{
	static const u8 Forms[SHAPE_COUNT][2] = { { 0, 0 }, { 4, 3 }, { 5, 4 }, { 16, 10 }, { 16, 9 } };
	if ((nShape == m_nShape && nBorder == m_nBorder) || nShape >= SHAPE_COUNT || nBorder > 2) return;
	m_nShape = nShape;
	m_nBorder = nBorder;
	unsigned pw = Forms[nShape][0], ph = Forms[nShape][1];
	if (!pw) { pw = m_nPanelWidth; ph = m_nPanelHeight; }
	if (!pw) { pw = m_nWidth; ph = m_nHeight; }
	m_nPicWidth = m_nWidth;
	m_nPicHeight = m_nHeight;
	if (3 * pw > 4 * ph) m_nPicWidth = m_nWidth * 4 * ph / (3 * pw);	// wider than 4:3: black on the sides
	else m_nPicHeight = m_nHeight * 3 * pw / (4 * ph);			// 5:4: black above and below
	if (m_nPicWidth + 8 > m_nWidth) m_nPicWidth = m_nWidth;			// nearly 4:3: fill it
	if (m_nPicHeight + 8 > m_nHeight) m_nPicHeight = m_nHeight;
	static const u8 Border[3] = { 0, 15, 40 };				// thousandths, on every side
	m_nPicWidth -= m_nPicWidth * 2 * Border[nBorder] / 1000;
	m_nPicHeight -= m_nPicHeight * 2 * Border[nBorder] / 1000;
	m_nPicWidth &= ~3u;
	s_nMapW = 0;
	memset ((void *) (uintptr) m_pFrameBuffer->GetBuffer (), 0, (size_t) m_pFrameBuffer->GetPitch () * m_nHeight * m_nPages);
	CLogger::Get ()->Write ("display", LogNotice, "form %u:%u, picture %ux%u", pw, ph, m_nPicWidth, m_nPicHeight);
	if (m_bSplash) Splash ();
	else Redraw ();
}

// one line of the PC, stretched; soft edges only where pixels meet
static void ScaleLine (u32 *pDest, const u32 *pSource, unsigned n)
{
	for (unsigned x = 0; x < n; x++)
	{
		u32 a = pSource[s_Left[x]], b = pSource[s_Left[x] + 1], m = s_Mix[x];
		u32 rb = a & 0xFF00FF, g = a & 0x00FF00;
		rb += ((b & 0xFF00FF) - rb) * m >> 8;
		g += ((b & 0x00FF00) - g) * m >> 8;
		pDest[x] = (rb & 0xFF00FF) | (g & 0x00FF00);
	}
}

// nLight: 256 as it is; less: darker, between the lines of a tube
static void MixLines (u32 *pDest, const u32 *a, const u32 *b, unsigned m, unsigned n, unsigned nLight)
{
	if (m == 0) b = a;
	uint8x8_t ma = vdup_n_u8 ((255 - m) * nLight >> 8), mb = vdup_n_u8 (m * nLight >> 8);
	for (unsigned x = 0; x < n; x += 4)
	{
		uint8x16_t va = vreinterpretq_u8_u32 (vld1q_u32 (a + x)), vb = vreinterpretq_u8_u32 (vld1q_u32 (b + x));
		uint16x8_t l = vmlal_u8 (vmull_u8 (vget_low_u8 (va), ma), vget_low_u8 (vb), mb);
		uint16x8_t h = vmlal_u8 (vmull_u8 (vget_high_u8 (va), ma), vget_high_u8 (vb), mb);
		vst1q_u32 (pDest + x, vreinterpretq_u32_u8 (vcombine_u8 (vrshrn_n_u16 (l, 8), vrshrn_n_u16 (h, 8))));
	}
}

// place of output pixel i (of nOut) in nIn pixels: 24.8, with steep edges
static void Place (unsigned i, unsigned nIn, unsigned nOut, unsigned *pLeft, unsigned *pMix, bool bSoft)
{
	int p = (int) (((2 * (u64) i + 1) * nIn * 256) / (2 * nOut)) - 128;
	if (p < 0) p = 0;
	unsigned nLeft = p >> 8;
	int m = p & 255;
	if (nOut > nIn && !bSoft) m = (m - 128) * (int) nOut / (int) nIn + 128;	// sharper the more it grows
	if (m < 0) m = 0;
	if (m > 255) m = 255;
	if (nLeft >= nIn - 1) { nLeft = nIn - 1; m = 0; }
	*pLeft = nLeft;
	*pMix = m;
}

void CDisplayPC::Draw (const u32 *pPixels, unsigned nPitch, unsigned w, unsigned h, unsigned nFilter, unsigned nLines)
{
	static bool s_bMapSoft;
	const bool bSoft = nFilter != FILTER_SHARP;
	if (w != s_nMapW || bSoft != s_bMapSoft)
	{
		for (unsigned x = 0; x < m_nPicWidth; x++)
		{
			unsigned l, m;
			Place (x, w, m_nPicWidth, &l, &m, bSoft);
			s_Left[x] = l == w - 1 && w > 1 ? l - 1 : l;
			s_Mix[x] = l == w - 1 && w > 1 ? 255 : m;
		}
		s_nMapW = w;
		s_bMapSoft = bSoft;
	}
	if (m_nPages <= 2) WaitShown ();
	m_nPage = (m_nPage + 1) % m_nPages;
	unsigned nPitchOut = m_pFrameBuffer->GetPitch ();
	u8 *pDest = (u8 *) (uintptr) m_pFrameBuffer->GetBuffer ()
		  + (size_t) (m_nPage * m_nHeight + (m_nHeight - m_nPicHeight) / 2) * nPitchOut
		  + ((m_nWidth - m_nPicWidth) / 2 & ~3u) * 4;
	if (m_nCornerOld)				// the picture does not cover the border
	{
		m_nCornerOld--;
		unsigned z = m_nHeight >= 900 ? 2 : 1, x0 = (m_nWidth - (CORNER_W + 1) * 8 * z) & ~3u;
		for (unsigned y = 8 * z; y < (8 + CORNER_H * 18) * z; y++)
		{
			volatile u32 *p = (u32 *) ((u8 *) (uintptr) m_pFrameBuffer->GetBuffer () + (size_t) (m_nPage * m_nHeight + y) * nPitchOut) + x0;
			for (unsigned x = 0; x < CORNER_W * 8 * z; x++) p[x] = 0;
		}
	}
	if (w == m_nPicWidth && h == m_nPicHeight && nFilter != FILTER_TUBE)	// point for point
	{
		for (unsigned y = 0; y < h; y++, pDest += nPitchOut)
		{
			const u32 *s = pPixels + y * nPitch;
			for (unsigned x = 0; x < w; x += 4) vst1q_u32 ((u32 *) pDest + x, vld1q_u32 (s + x));
		}
		h = 0;
	}
	int Have[2] = { -1, -1 };
	for (unsigned y = 0; h && y < m_nPicHeight; y++, pDest += nPitchOut)
	{
		unsigned l, m;
		Place (y, h, m_nPicHeight, &l, &m, bSoft);
		unsigned nLight = 256;
		if (nFilter == FILTER_TUBE && nLines && m_nPicHeight >= nLines * 5 / 2)	// dark between two lines of the console
		{
			int t = (int) ((2 * y + 1) * nLines * 256 / m_nPicHeight & 511) - 256;	// 0: the middle of a line
			nLight = 256 - (t * t >> 9);
		}
		unsigned l2 = l + 1 < h ? l + 1 : l;
		if (Have[l & 1] != (int) l) { ScaleLine (s_Line[l & 1], pPixels + l * nPitch, m_nPicWidth); Have[l & 1] = l; }
		if (m && Have[l2 & 1] != (int) l2) { ScaleLine (s_Line[l2 & 1], pPixels + l2 * nPitch, m_nPicWidth); Have[l2 & 1] = l2; }
		MixLines ((u32 *) pDest, s_Line[l & 1], s_Line[l2 & 1], m, m_nPicWidth, nLight);
	}
	DrawCorner ((u8 *) (uintptr) m_pFrameBuffer->GetBuffer () + (size_t) m_nPage * m_nHeight * nPitchOut);
	DataSyncBarrier ();
	m_pFrameBuffer->SetVirtualOffset (0, m_nPage * m_nHeight);
	m_nDrawn = CTimer::GetClockTicks ();
	Flipped ();
}

extern "C" const u8 px_font[256 * 16];

// beside the picture on a wide monitor, else over its corner
void CDisplayPC::DrawCorner (u8 *pPage)
{
	const unsigned nChars = CORNER_W, nLines = CORNER_H, z = m_nHeight >= 900 ? 2 : 1, w = nChars * 8 * z, h = nLines * 18 * z;
	unsigned nPitch = m_pFrameBuffer->GetPitch (), x0 = (m_nWidth - w - 8 * z) & ~3u, y0 = 8 * z;
	bool bBeside = (m_nWidth - m_nPicWidth) / 2 >= w + 8 * z;
	if (!m_Corner[0] && !bBeside) return;
	u8 Text[nLines][nChars] = { { 0 } };
	unsigned l = 0, c = 0;
	for (const char *s = m_Corner; *s && l < nLines; s++)
	{
		if (*s == '\n') { l++; c = 0; }
		else if (c < nChars) Text[l][c++] = *s;
	}
	for (unsigned y = 0; y < h; y++)
	{
		unsigned nLine = y / z / 18, r = y / z % 18;
		if (!bBeside && nLine > l) break;		// covers no more of the picture than needed
		u32 *p = (u32 *) (pPage + (y0 + y) * nPitch) + x0;
		for (unsigned x = 0; x < w; x++)
		{
			unsigned b = x / z % 8;
			bool bOn = r >= 1 && r < 17 && px_font[Text[nLine][x / z / 8] * 16 + r - 1] & 0x80 >> b;
			p[x] = bOn ? 0xFFC040 : 0;
		}
	}
}

void CDisplayPC::SetCorner (const char *pText)
{
	if (strcmp (m_Corner, pText) == 0) return;
	strncpy (m_Corner, pText, sizeof m_Corner - 1);
	m_nCornerOld = m_nPages;
	if (CTimer::GetClockTicks () - m_nDrawn > 200000) Redraw ();	// else it comes with the next picture
}

void CDisplayPC::Hold (bool bHold)
{
	if (bHold == m_bHold) return;
	m_bHold = bHold;
	if (bHold && !m_bSplash) memset ((void *) (uintptr) m_pFrameBuffer->GetBuffer (), 0, (size_t) m_pFrameBuffer->GetPitch () * m_nHeight * m_nPages);
	else Redraw ();
}

void CDisplayPC::Redraw (void)
{
	if (m_bHold) return;
	const TPicture *p = s_Picture[s_nRead];
	if (m_nShown && p->w && p->h) Draw (p->Pixels, p->w, p->w, p->h, m_nFilter, p->lines);
}

void CDisplayPC::Show (const u32 *pPixels, unsigned w, unsigned h) { m_bSplash = false; Draw (pPixels, w, w, h); }

// how the last seconds were, for the log
unsigned CDisplayPC::Behind (unsigned *pMissed)
{
	static unsigned s_nWas;
	unsigned n = m_nBehind, nMissed = s_nMissed;
	*pMissed = nMissed - s_nWas;
	s_nWas = nMissed;
	m_nBehind = m_nMaxUs = 0;
	return n;
}

void CDisplayPC::Update (void)
{
	if (!(s_nReady & 4)) return;
	if (m_nPages <= 2 && !IsShown ()) return;	// the newest one is taken when there is room for it
	s_nRead = __atomic_exchange_n (&s_nReady, s_nRead, __ATOMIC_ACQ_REL) & 3;
	unsigned t = CTimer::GetClockTicks ();
	const TPicture *p = s_Picture[s_nRead];
	if (m_bSplash)				// a PC that is just starting shows nothing yet
	{
		size_t i = 0, n = (size_t) p->w * p->h;
		while (i < n && (p->Pixels[i] & 0xFFFFFF) == 0) i++;
		if (i == n) return;
		m_bSplash = false;
	}
	if (m_bHold) return;
	if (p->w && p->h) Draw (p->Pixels, p->w, p->w, p->h, m_nFilter, p->lines);
	t = CTimer::GetClockTicks () - t;
	if (t > m_nMaxUs) m_nMaxUs = t;
	unsigned nBehind = CTimer::GetClockTicks () - p->nTime;
	if (nBehind > m_nBehind) m_nBehind = nBehind;
	m_nShown++;
}

// ---------------- start picture ----------------

#define SPLASH_W	960
#define SPLASH_H	720
asm (".section .rodata\n.balign 4\ns_Splash: .incbin \"" SPLASH_FILE "\"\n.previous");	// scripts/gen-splash.py
extern "C" const u32 s_Splash[];

static u32 *s_pSplash;				// the picture as it is
static const u32 s_Dots[2] = { 0x3A4458, 0xFFC24A };

void CDisplayPC::Splash (void)
{
	if (!s_pSplash)
	{
		s_pSplash = (u32 *) malloc (SPLASH_W * SPLASH_H * 4);
		if (!s_pSplash) return;
		const u8 *p = (const u8 *) (s_Splash + 256);
		for (unsigned i = 0; i < SPLASH_W * SPLASH_H; i++) s_pSplash[i] = s_Splash[p[i]];
	}
	DrawSplash ();
}

// with its dots, the text and how far it is
void CDisplayPC::DrawSplash (void)
{
	static u32 *s_pPixels;
	if (!s_pPixels) s_pPixels = (u32 *) malloc (SPLASH_W * SPLASH_H * 4);
	if (!s_pPixels || !s_pSplash) return;
	memcpy (s_pPixels, s_pSplash, SPLASH_W * SPLASH_H * 4);
	auto Box = [&] (unsigned x, unsigned y, unsigned w, unsigned h, u32 c) { for (unsigned j = y; j < y + h; j++) for (unsigned i = x; i < x + w; i++) s_pPixels[j * SPLASH_W + i] = c; };
	for (unsigned i = 0; i < 3; i++) Box (459 + i * 18, 472, 6, 6, s_Dots[m_nBlink / 35 % 3 == i]);

	char Text[sizeof m_Status];			// "copying, 40 %": the number becomes a bar
	strcpy (Text, m_Status);
	int nPercent = -1;
	unsigned n = strlen (Text);
	if (n && Text[n - 1] == '%')
	{
		while (n && (Text[n - 1] == '%' || Text[n - 1] == ' ')) n--;
		unsigned nEnd = n;
		while (n && Text[n - 1] >= '0' && Text[n - 1] <= '9') n--;
		nPercent = 0;
		for (unsigned i = n; i < nEnd; i++) nPercent = nPercent * 10 + Text[i] - '0';
		while (n && (Text[n - 1] == ' ' || Text[n - 1] == ',')) n--;
		Text[n] = 0;
	}
	const px_face &F = px_faces[1];
	unsigned nWidth = 0;
	for (const char *p = Text; *p; p++) nWidth += F.glyph[(u8) *p].advance;
	int x = (SPLASH_W - (int) nWidth) / 2;
	for (const char *p = Text; *p; p++)
	{
		const px_glyph &G = F.glyph[(u8) *p];
		const u8 *d = F.data + G.at;
		for (unsigned j = 0; j < G.h; j++)
			for (unsigned i = 0; i < G.w; i++, d++)
			{
				int px = x + G.x + (int) i, py = 512 + G.y + (int) j;
				if (!*d || px < 0 || px >= SPLASH_W || py < 0 || py >= SPLASH_H) continue;
				u32 &c = s_pPixels[py * SPLASH_W + px], nResult = 0;
				for (unsigned k = 0; k < 24; k += 8) nResult |= (((c >> k & 255) * (255 - *d) + (0xC9CBD6u >> k & 255) * *d) / 255) << k;
				c = nResult;
			}
		x += G.advance;
	}
	if (nPercent >= 0)				// in the colours of the gem
	{
		static const u32 Colors[4] = { 0x5FBF98, 0x7FA0E6, 0xE79ED0, 0xE2606A };
		if (nPercent > 100) nPercent = 100;
		Box (320, 560, 320, 4, 0x3A4458);
		for (int i = 0; i < 320 * nPercent / 100; i++) Box (320 + i, 560, 1, 4, Colors[i / 80]);
	}

	m_bSplash = false;				// no dots while the page changes
	for (unsigned i = 0; i < m_nPages; i++) Draw (s_pPixels, SPLASH_W, SPLASH_W, SPLASH_H);
	m_bSplash = true;
}

// a rectangle of the start picture, on all pages
// volatile: this memory takes aligned accesses only, so single pixels
void CDisplayPC::FillSplash (unsigned x, unsigned y, unsigned w, unsigned h, u32 nColor)
{
	unsigned nPitch = m_pFrameBuffer->GetPitch ();
	unsigned x0 = x * m_nPicWidth / SPLASH_W, x1 = (x + w) * m_nPicWidth / SPLASH_W;
	unsigned y0 = y * m_nPicHeight / SPLASH_H, y1 = (y + h) * m_nPicHeight / SPLASH_H;
	u8 *p = (u8 *) (uintptr) m_pFrameBuffer->GetBuffer ()
	      + (size_t) ((m_nHeight - m_nPicHeight) / 2) * nPitch
	      + ((m_nWidth - m_nPicWidth) / 2 & ~3u) * 4;
	for (unsigned n = 0; n < m_nPages; n++, p += (size_t) m_nHeight * nPitch)
		for (y = y0; y < y1; y++)
			for (x = x0; x < x1; x++) ((volatile u32 *) (p + y * nPitch))[x] = nColor;
}

void CDisplayPC::Blink (void)
{
	if (!m_bSplash || m_nBlink++ % 35) return;
	for (unsigned i = 0; i < 3; i++)		// as drawn at 960 x 720: 428 + i * 44, 640, 16 x 16, at 40 % (scripts/gen-splash.py)
		FillSplash (459 + i * 18, 472, 6, 6, s_Dots[m_nBlink / 35 % 3 == i]);
}

void CDisplayPC::Status (const char *pText)
{
	strncpy (m_Status, pText, sizeof m_Status - 1);
	if (m_bSplash) DrawSplash ();
}

// 80 x 25 characters, Circle's 8x16 font (Latin-1), UTF-8 umlauts
void CDisplayPC::Text (const char *pTitle, const char *pText)
{
	if (!m_pFrameBuffer) return;
	m_bSplash = false;
	static u32 Pixels[640 * 400];
	for (u32 &p : Pixels) p = 0x0000A8;
	auto Line = [&] (const char *p, unsigned x0, unsigned y, u32 nColor) -> const char *
	{
		unsigned x = x0;
		for (; *p && *p != '\n'; p++)
		{
			u8 c = *p;
			if (c == 0xC3 && p[1]) c = (u8) *++p + 0x40;
			if (c == ' ') { x++; continue; }
			if (x >= 78 || c < Font8x16.first_char || c > Font8x16.last_char) continue;
			const u8 *g = (const u8 *) Font8x16.data + (c - Font8x16.first_char) * 16;
			for (unsigned r = 0; r < 16; r++)
				for (unsigned b = 0; b < 8; b++)
					if (g[r] & 0x80 >> b) Pixels[(y * 16 + r) * 640 + x * 8 + b] = nColor;
			x++;
		}
		return *p ? p + 1 : p;
	};
	Line (pTitle, 4, 3, 0xFFA000);
	for (unsigned y = 6; y < 24 && *pText; y++) pText = Line (pText, 4, y, 0xFFFFFF);
	for (unsigned i = 0; i < m_nPages; i++) Draw (Pixels, 640, 640, 400);
}
