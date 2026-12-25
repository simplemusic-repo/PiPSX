//
// shot.cpp
//
#include "shot.h"
#include "../core/pipsx.h"
#include "../core/menu.h"
#include <circle/alloc.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/util.h>

static u32 *volatile s_pPixels;
static unsigned s_nWidth, s_nHeight;
static char s_Message[40];
static volatile unsigned s_nUntil;

static void Say (const char *p1, const char *p2)
{
	CString Text;
	Text.Format ("%s\n%s", p1, p2);
	strncpy (s_Message, Text, sizeof s_Message - 1);
	s_nUntil = CTimer::Get ()->GetTicks () + 3 * HZ;
}

const char *ShotMessage (void)
{
	return s_nUntil && (int) (s_nUntil - CTimer::Get ()->GetTicks ()) > 0 ? s_Message : "";
}

static void Put32 (u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static u32 Crc (const u8 *p, size_t n)
{
	static u32 Table[256];
	if (!Table[1])
		for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320 : c >> 1; Table[i] = c; }
	u32 c = ~0u;
	while (n--) c = Table[(c ^ *p++) & 255] ^ c >> 8;
	return ~c;
}

// the length is at o, the type behind it, n bytes are there already
static u8 *Close (u8 *o, const char *pType, u32 n)
{
	Put32 (o, n);
	memcpy (o + 4, pType, 4);
	Put32 (o + 8 + n, Crc (o + 4, 4 + n));
	return o + 12 + n;
}

// The picture was made for a 4:3 monitor: 320x240, 256x240 and so on become that shape.
// Not compressed; the lines between two of the PC are a mix of them.
static bool Write (const u32 *pPixels, unsigned w, unsigned h, const char *pPath)
{
	unsigned nOut = w * 3 / 4 > h ? w * 3 / 4 : h;
	u32 nLine = 1 + w * 3, nRaw = nOut * nLine, nBlocks = (nRaw + 65534) / 65535, nData = 2 + nRaw + nBlocks * 5 + 4;
	u8 *pFile = (u8 *) malloc (8 + 25 + 12 + nData + 12), *pRow = (u8 *) malloc (nLine), *o = pFile;
	bool bOK = false;
	if (pFile && pRow)
	{
		static const u8 Magic[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
		memcpy (o, Magic, 8);
		o += 8;
		Put32 (o + 8, w);
		Put32 (o + 12, nOut);
		o[16] = 8; o[17] = 2; o[18] = o[19] = o[20] = 0;		// RGB, 8 bits each
		o = Close (o, "IHDR", 13);
		u8 *d = o + 8;
		*d++ = 0x78; *d++ = 0x01;
		u32 a = 1, b = 0, nLeft = nRaw, nBlock = 0;
		for (unsigned y = 0; y < nOut; y++)
		{
			int nPos = (int) ((2 * y + 1) * h * 128 / nOut) - 128;
			if (nPos < 0) nPos = 0;
			unsigned l = nPos >> 8, m = nPos & 255, l2 = l + 1 < h ? l + 1 : l;
			const u32 *p1 = pPixels + l * w, *p2 = pPixels + l2 * w;
			pRow[0] = 0;
			for (unsigned x = 0; x < w; x++)
				for (unsigned c = 0; c < 3; c++)
				{
					int v1 = p1[x] >> (16 - 8 * c) & 255, v2 = p2[x] >> (16 - 8 * c) & 255;
					pRow[1 + 3 * x + c] = v1 + (((v2 - v1) * (int) m) >> 8);
				}
			for (u32 i = 0; i < nLine; i++)
			{
				if (!nBlock)
				{
					nBlock = nLeft > 65535 ? 65535 : nLeft;
					*d++ = nBlock == nLeft;
					*d++ = nBlock; *d++ = nBlock >> 8; *d++ = ~nBlock; *d++ = ~nBlock >> 8;
				}
				*d++ = pRow[i];
				a += pRow[i]; if (a >= 65521) a -= 65521;
				b += a; if (b >= 65521) b -= 65521;
				nBlock--;
				nLeft--;
			}
			if (y % 32 == 0) px_yield ();			// the other helpers
		}
		Put32 (d, b << 16 | a);
		o = Close (o, "IDAT", nData);
		o = Close (o, "IEND", 0);
		int fd = px_open (pPath, 1, 1, 1);
		if (fd >= 0)
		{
			long n = o - pFile;
			bOK = px_write (fd, pFile, n) == n;
			if (px_close (fd) != 0) bOK = false;
		}
	}
	free (pFile);
	free (pRow);
	return bOK;
}

static void ShotThread (void *)
{
	for (;;)
	{
		u32 *p = s_pPixels;
		if (!p) { px_sleep_ms (20); continue; }
		DataMemBarrier ();
		CString Dir, Path, Name;
		Dir.Format ("%s/scr", px_root ());
		px_mkdir (Dir);
		int64_t nSize;
		int nDir;
		uint32_t nTime;
		unsigned n = 1;
		do { Name.Format ("Bild%03u.png", n); Path.Format ("%s/%s", (const char *) Dir, (const char *) Name); }
		while (px_stat (Path, &nSize, &nDir, &nTime) && ++n < 1000);
		bool bOK = n < 1000 && Write (p, s_nWidth, s_nHeight, Path);
		px_log ("screenshot %s %ux%u %s", (const char *) Name, s_nWidth, s_nHeight, bOK ? "saved" : "FAILED");
		if (bOK) Say (options.language ? "Saved:" : "Gespeichert:", Name);
		else Say (options.language ? "Screenshot" : "Bild nicht", options.language ? "failed" : "gespeichert");
		free (p);
		DataMemBarrier ();
		s_pPixels = nullptr;
	}
}

void ShotTake (CDisplayPC &rDisplay)
{
	static bool s_bThread;
	if (s_pPixels) return;			// the last one is still being written
	u32 *p = rDisplay.CopyPicture (&s_nWidth, &s_nHeight);
	if (!p) return;
	DataMemBarrier ();
	s_pPixels = p;
	if (!s_bThread) { s_bThread = true; px_thread (ShotThread, nullptr, 3, "screenshot"); }
}
