//
// display.h -- the picture of the PC on the monitor, scaled to 4:3
//
#ifndef _display_h
#define _display_h

#include <circle/bcmframebuffer.h>
#include <circle/types.h>

class CDisplayPC
{
public:
	CDisplayPC (void);
	bool Initialize (void);
	// SHAPE_ of menu.h: form of the monitor; border: 0 none, 1 narrow, 2 wide
	void SetShape (unsigned nShape, unsigned nBorder);
	void SetFilter (unsigned nFilter) { if (nFilter != m_nFilter) { m_nFilter = nFilter; Redraw (); } }	// FILTER_ of menu.h
	void Splash (void);			// the start picture, until the PC shows something
	void Status (const char *pText);	// small line below it
	void Blink (void);			// its three dots; called by the timer, 100 times a second
	bool IsSplash (void) const { return m_bSplash; }
	unsigned Behind (unsigned *pMissed);	// us a picture waited at most, and how many were never shown
	void Update (void);			// core 0: shows a new picture if there is one
	void Show (const u32 *pPixels, unsigned w, unsigned h);	// at once, instead of the PC
	void Redraw (void);			// the last picture of the PC again
	void Hold (bool bHold);			// black instead of the PC, while the monitor changes its rate
	void SetCorner (const char *pText);	// up to 5 lines of 12 characters at the top right
	void Text (const char *pTitle, const char *pText);	// full screen message

	// lines for the firmware that make the monitor run at this rate (RATE_ of hdmi.h)
	// 1: the monitor says it can; 2: one may try; 0: no
	int RateLines (int nRate, char *pText, unsigned nSize) const;
	// The monitor takes another rate while it runs, by longer gaps between the
	// lines; so never more than at the start. In thousandths of Hz, 0: as at the
	// start. Returns the new rate, 0: not possible.
	unsigned Follow (unsigned nRate);
	void Measure (void);			// the rate the monitor runs at, once
	void Watch (void);			// for the log: is the signal steady?
	unsigned BaseRate (void) const { return m_nBaseRate; }
	bool CanShow (unsigned nRate) const;	// not too slow for the monitor
	unsigned MonitorId (void) const;	// 0: not known
	// a copy of the PC's picture; the caller frees it
	u32 *CopyPicture (unsigned *pWidth, unsigned *pHeight) const;

	unsigned GetWidth (void) const { return m_nWidth; }
	unsigned GetHeight (void) const { return m_nHeight; }
	unsigned m_nShown, m_nMaxUs;

private:
	void Draw (const u32 *pPixels, unsigned nPitch, unsigned w, unsigned h, unsigned nFilter = 0, unsigned nLines = 0);

	void DrawCorner (u8 *pPage);
	bool IsShown (void);
	unsigned m_nBehind = 0, m_nDrawn = 0;
	void WaitShown (void);			// the page to draw into is no longer on the monitor
	void Flipped (void);			// a new page has been handed to the monitor

	void FillSplash (unsigned x, unsigned y, unsigned w, unsigned h, u32 nColor);
	void DrawSplash (void);

	volatile bool m_bSplash;
	bool m_bHold;
	unsigned m_nBlink, m_nFilter = 0;
	char m_Status[64];
	CBcmFrameBuffer *m_pFrameBuffer;
	char m_Corner[64];
	unsigned m_nCornerOld;			// pages with an older text in the corner
	unsigned m_nWidth, m_nHeight;		// of the screen
	unsigned m_nPicWidth, m_nPicHeight;	// the 4:3 picture in it
	unsigned m_nPanelWidth, m_nPanelHeight;	// form of the glass, 0: not known
	unsigned m_nShape, m_nBorder;
	unsigned m_nSignalWidth, m_nSignalHeight, m_nBlocks;	// what the monitor gets; its EDID
	u8 m_EDID[256];
	unsigned m_nPage, m_nPages;
	unsigned m_nBaseRate, m_nBaseGap, m_nLineLength;	// at the start
	unsigned m_nFlipTicks, m_nFlipLine;	// when the last page was handed over, and the line then
};

#endif
