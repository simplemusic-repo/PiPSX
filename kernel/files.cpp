//
// files.cpp -- files of the data partition for the emulator core
//
#include "../core/pipsx.h"
#include <circle/alloc.h>
#include <circle/logger.h>
#include <circle/memory.h>
#include <circle/multicore.h>
#include <circle/timer.h>
#include "files.h"
#include "net/update.h"
extern "C" {
#include "../core/psx.h"
}
#include "../core/menu.h"
#include <circle/string.h>
#include <circle/util.h>
#include <fatfs/ff.h>

#define FILES	64
#define MAP	1024		// words of the cluster map of a big file

// A game is kept in memory: the "files" thread fetches it piece by piece while it
// already runs, then the card is left alone.
#define UNIT	(128 * 1024)	// read at once
#define BLOCK	(4 * 1024 * 1024)	// taken from the memory at once and never given back, only used again
// stays free for everything else, once a game runs: other resolutions, saved states, the network
#define KEEP	(CMemorySystem::Get ()->GetMemSize () < 0x28000000 ? 72ul * 1024 * 1024 : 160ul * 1024 * 1024)
struct TCache
{
	FIL File;			// its own, so that nobody else moves its position
	DWORD *pMap;
	u64 nSize;
	unsigned nUnits, nLoaded;
	volatile unsigned nNext;	// where the game reads, from there on
	unsigned nStart;		// s
	u8 **ppBlock;
	volatile u8 *pState;		// of each unit, 1: there
	bool bEnd;			// all there, or no more memory
};

struct TFile { FIL File; bool bUsed, bDirty; DWORD *pMap; TCache *pCache; s64 nPos; };
static TFile *s_pFile[FILES];

// FatFs is used by one thread at a time. While it waits for the card the others of
// its core go on: so who waits for the lock has to let them, too.
static volatile int s_nLock;
void FilesLock (void)
{
	if (!__atomic_exchange_n (&s_nLock, 1, __ATOMIC_ACQUIRE)) return;
	while (__atomic_exchange_n (&s_nLock, 1, __ATOMIC_ACQUIRE)) px_wait ();
	px_go ();
}
void FilesUnlock (void) { __atomic_store_n (&s_nLock, 0, __ATOMIC_RELEASE); px_wake (); }
struct CGuard { CGuard (void) { FilesLock (); } ~CGuard (void) { FilesUnlock (); } };

static const char *Path (const char *p, CString *pBuffer)
{
	if (strncmp (p, "SD:", 3) == 0) pBuffer->Format ("%s", p);
	else pBuffer->Format ("SD:/%s", p[0] == '/' ? p + 1 : p);
	return *pBuffer;
}

// seeking in a big file without following its cluster chain every time
template <class T> static void MakeMap (T *f)
{
	if (f->pMap || f_size (&f->File) < 1024 * 1024) return;
	for (unsigned n = MAP; n <= 64 * MAP; n *= 8)
	{
		f->pMap = (DWORD *) malloc (n * sizeof (DWORD));
		f->pMap[0] = n;
		f->File.cltbl = f->pMap;
		if (f_lseek (&f->File, CREATE_LINKMAP) == FR_OK) return;
		f->File.cltbl = nullptr;
		free (f->pMap);
		f->pMap = nullptr;
	}
}

template <class T> static void DropMap (T *f)
{
	f->File.cltbl = nullptr;
	free (f->pMap);
	f->pMap = nullptr;
}

// ---------------- games in memory ----------------

static u8 *s_pFree[1024];			// blocks of games that have ended
static unsigned s_nFree;
static volatile int s_nLoading, s_nLoaded;	// 1: something is being loaded; how many MB of it

static u8 *GetBlock (void)
{
	if (s_nFree) return s_pFree[--s_nFree];
	if (CMemorySystem::Get ()->GetHeapFreeSpace (HEAP_ANY) < KEEP + BLOCK) return nullptr;
	return (u8 *) CMemorySystem::HeapAllocate (BLOCK, HEAP_ANY);
}

static void MakeCache (TFile *f, const char *pName)
{
	if (strncmp (pName, "SD:/games/", 10) != 0 || f_size (&f->File) < 1024 * 1024) return;
	TCache *c = (TCache *) malloc (sizeof (TCache));
	memset (c, 0, sizeof *c);
	if (f_open (&c->File, pName, FA_READ) != FR_OK) { free (c); return; }
	MakeMap (c);
	c->nSize = f_size (&c->File);
	c->nUnits = (c->nSize + UNIT - 1) / UNIT;
	unsigned nBlocks = (c->nSize + BLOCK - 1) / BLOCK;
	c->ppBlock = (u8 **) malloc (nBlocks * sizeof (u8 *));
	memset (c->ppBlock, 0, nBlocks * sizeof (u8 *));
	c->pState = (u8 *) malloc (c->nUnits);
	memset ((void *) c->pState, 0, c->nUnits);
	c->nStart = CTimer::Get ()->GetUptime ();
	f->nPos = 0;
	f->pCache = c;
}

static void DropCache (TFile *f)
{
	TCache *c = f->pCache;
	if (!c) return;
	f->pCache = nullptr;
	for (unsigned i = 0; i < (c->nSize + BLOCK - 1) / BLOCK; i++)
		if (c->ppBlock[i] && s_nFree < sizeof s_pFree / sizeof *s_pFree) s_pFree[s_nFree++] = c->ppBlock[i];
	f_close (&c->File);
	DropMap (c);
	free (c->ppBlock);
	free ((void *) c->pState);
	free (c);
}

// one unit of one file; false: nothing left to do
static bool LoadUnit (void)
{
	CGuard Guard;
	for (int i = 0; i < FILES && s_pFile[i]; i++)
	{
		TCache *c = s_pFile[i]->bUsed ? s_pFile[i]->pCache : nullptr;
		if (!c || c->bEnd) continue;
		unsigned u = c->nNext < c->nUnits ? c->nNext : 0;
		for (unsigned n = 0; n < c->nUnits && c->pState[u]; n++) u = u + 1 < c->nUnits ? u + 1 : 0;
		u8 *&pBlock = c->ppBlock[(u64) u * UNIT / BLOCK];
		if (!c->pState[u] && !pBlock) pBlock = GetBlock ();
		if (c->pState[u] || !pBlock)
		{
			c->bEnd = true;
			CLogger::Get ()->Write ("files", LogNotice, "%u of %u MB of the game are in memory, after %u s%s", (unsigned) ((u64) c->nLoaded * UNIT / 0x100000),
						(unsigned) (c->nSize / 0x100000), CTimer::Get ()->GetUptime () - c->nStart, pBlock ? "" : ": no room for more");
			continue;
		}
		UINT n = c->nSize - (u64) u * UNIT < UNIT ? (UINT) (c->nSize - (u64) u * UNIT) : UNIT, nDone = 0;
		if (f_lseek (&c->File, (u64) u * UNIT) != FR_OK || f_read (&c->File, pBlock + (u64) u * UNIT % BLOCK, n, &nDone) != FR_OK || nDone != n)
		{
			c->bEnd = true;			// the game reads it itself and sees the error
			CLogger::Get ()->Write ("files", LogError, "the game cannot be read into memory");
			continue;
		}
		__atomic_store_n (&c->pState[u], 1, __ATOMIC_RELEASE);
		c->nLoaded++;
		s_nLoaded = (u64) c->nLoaded * UNIT / 0x100000;
		c->nNext = u + 1;
		return true;
	}
	return false;
}

static long CacheRead (TFile *f, u8 *pTo, size_t n)
{
	TCache *c = f->pCache;
	long nDone = 0;
	if (f->nPos >= (s64) c->nSize) return 0;
	if (n > c->nSize - f->nPos) n = c->nSize - f->nPos;
	while (n)
	{
		unsigned u = f->nPos / UNIT, nAt = f->nPos % UNIT;
		size_t nPart = UNIT - nAt < n ? UNIT - nAt : n;
		if (__atomic_load_n (&c->pState[u], __ATOMIC_ACQUIRE)) memcpy (pTo, c->ppBlock[(u64) u * UNIT / BLOCK] + f->nPos % BLOCK, nPart);
		else
		{
			CGuard Guard;
			UINT nGot;
			c->nNext = u;			// what comes after it is wanted soon
			if (f_lseek (&f->File, f->nPos) != FR_OK || f_read (&f->File, pTo, nPart, &nGot) != FR_OK || nGot != nPart) return -1;
		}
		f->nPos += nPart; pTo += nPart; n -= nPart; nDone += nPart;
	}
	return nDone;
}

int FilesLoading (void) { return s_nLoading ? 1 + s_nLoaded : 0; }

// While the card is busy, the other threads of this core get their turn
extern void (*g_pSDCardWait) (void);
static void CardWait (void) { if (CMultiCoreSupport::ThisCore () != 0) px_wait (); }

// core 3: everything on the card that nobody has to wait for
void FilesThread (void *)
{
	g_pSDCardWait = CardWait;
	u64 nLast = 0;
	for (;;)
	{
		u64 t = CTimer::GetClockTicks64 ();
		if (t - nLast >= 2000000)
		{
			static unsigned s_nTurn;
			nLast = t;
			FilesSync ();			// memory cards: soon
			if (menu_is_open () || ++s_nTurn % 5 == 0) FilesFlushLog ();
		}
		// while a game starts, the card belongs to it; its memory is taken first, too
		s_nLoading = psx_doing () == DO_START || bm_upd_busy () ? 1 : LoadUnit ();	// nor during an update
		px_go ();
		// most of the time belongs to the others
		px_sleep_ms (!s_nLoading ? 50 : RASPPI == 3 ? 12 : 4);		// on the Pi 3 the card also costs core 0 time
	}
}

// also what is written only now and then (hard disks): called by the main loop
void FilesSync (void)
{
	CGuard Guard;
	for (int i = 0; i < FILES && s_pFile[i]; i++)
		if (s_pFile[i]->bUsed && s_pFile[i]->bDirty) { f_sync (&s_pFile[i]->File); s_pFile[i]->bDirty = false; }
}

extern "C" {

const char *px_root (void) { return "SD:"; }

int px_open (const char *pPath, int bWrite, int bCreate, int bTruncate)
{
	if (!pPath[0]) return -1;
	CGuard Guard;
	for (int i = 0; i < FILES; i++)
	{
		if (!s_pFile[i]) { s_pFile[i] = (TFile *) malloc (sizeof (TFile)); s_pFile[i]->bUsed = false; }
		TFile *f = s_pFile[i];
		if (f->bUsed) continue;
		memset (f, 0, sizeof *f);
		BYTE nMode = FA_READ | (bWrite ? FA_WRITE : 0);
		nMode |= bCreate && bTruncate ? FA_CREATE_ALWAYS : bCreate ? FA_OPEN_ALWAYS : FA_OPEN_EXISTING;
		CString Name;
		FRESULT r = f_open (&f->File, Path (pPath, &Name), nMode);
		if (r != FR_OK)
		{
			CLogger::Get ()->Write ("files", LogDebug, "%s: error %d", (const char *) Name, (int) r);
			return -1;
		}
		if (bTruncate && !bCreate) f_truncate (&f->File);
		MakeMap (f);
		if (!bWrite) MakeCache (f, Name);
		f->bUsed = true;
		return i;
	}
	return -1;
}

int px_close (int fd)
{
	CGuard Guard;
	TFile *f = s_pFile[fd];
	DropCache (f);
	bool bOK = f_close (&f->File) == FR_OK;
	DropMap (f);
	f->bUsed = false;
	return bOK ? 0 : -1;
}

s64 px_size (int fd) { return f_size (&s_pFile[fd]->File); }

s64 px_seek (int fd, s64 nPos)
{
	TFile *f = s_pFile[fd];
	if (f->pCache) { f->nPos = nPos < 0 ? 0 : nPos; return f->nPos; }
	if ((s64) f_tell (&f->File) == nPos) return nPos;
	CGuard Guard;
	if (nPos > (s64) f_size (&f->File)) DropMap (f);
	if (f_lseek (&f->File, nPos) != FR_OK) return -1;
	return f_tell (&f->File);
}

long px_read (int fd, void *pBuffer, size_t n)
{
	if (s_pFile[fd]->pCache) return CacheRead (s_pFile[fd], (u8 *) pBuffer, n);
	CGuard Guard;
	UINT nDone;
	return f_read (&s_pFile[fd]->File, pBuffer, n, &nDone) == FR_OK ? (long) nDone : -1;
}

long px_write (int fd, const void *pBuffer, size_t n)
{
	CGuard Guard;
	TFile *f = s_pFile[fd];
	if (f->pMap && f_tell (&f->File) + n > f_size (&f->File)) DropMap (f);
	UINT nDone;
	f->bDirty = true;
	return f_write (&f->File, pBuffer, n, &nDone) == FR_OK ? (long) nDone : -1;
}

int px_truncate (int fd, s64 nSize)
{
	CGuard Guard;
	TFile *f = s_pFile[fd];
	DropMap (f);
	if (f_lseek (&f->File, nSize) != FR_OK || (s64) f_tell (&f->File) != nSize) return 0;
	return f_truncate (&f->File) == FR_OK;
}

int px_sync (int fd) { CGuard Guard; return f_sync (&s_pFile[fd]->File) == FR_OK; }

int px_stat (const char *pPath, s64 *pSize, int *pDir, u32 *pTime)
{
	if (!pPath[0]) return 0;			// no name is no file, not the root (as on Linux)
	CGuard Guard;
	CString Name;
	Path (pPath, &Name);
	size_t n = Name.GetLength ();
	char *p = (char *) (const char *) Name;
	while (n > 4 && p[n - 1] == '/') p[--n] = 0;
	*pSize = 0; *pDir = 1; *pTime = 0;
	if (n <= 4) return 1;				// the root itself
	FILINFO Info;
	if (f_stat (p, &Info) != FR_OK) return 0;
	*pSize = Info.fsize;
	*pDir = (Info.fattrib & AM_DIR) != 0;
	// good enough for file dates in folders shown as a disk
	unsigned y = (Info.fdate >> 9) + 10, m = Info.fdate >> 5 & 15, d = Info.fdate & 31;
	static const u16 Days[16] = { 0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365, 365, 365 };
	u32 nDays = y * 365 + (y + 1) / 4 + Days[m] + (m > 2 && (y + 2) % 4 == 0) + (d ? d - 1 : 0);
	*pTime = nDays * 86400 + (Info.ftime >> 11) * 3600 + (Info.ftime >> 5 & 63) * 60 + (Info.ftime & 31) * 2;
	return 1;
}

int px_mkdir (const char *p) { CGuard Guard; CString n; return f_mkdir (Path (p, &n)) == FR_OK; }
int px_unlink (const char *p) { CGuard Guard; CString n; return f_unlink (Path (p, &n)) == FR_OK; }

void px_utime (const char *p, u32 nStamp)
{
	CGuard Guard;
	CString n;
	FILINFO Info;
	Info.fdate = nStamp >> 16;
	Info.ftime = nStamp & 0xFFFF;
	if (Info.fdate) f_utime (Path (p, &n), &Info);
}

int px_rename (const char *pFrom, const char *pTo)
{
	CGuard Guard;
	CString a, b;
	f_unlink (Path (pTo, &b));
	return f_rename (Path (pFrom, &a), b) == FR_OK;
}

void *px_opendir (const char *p)
{
	if (!p[0]) return nullptr;
	CGuard Guard;
	CString n;
	DIR *pDir = (DIR *) malloc (sizeof (DIR));
	if (f_opendir (pDir, Path (p, &n)) == FR_OK) return pDir;
	free (pDir);
	return nullptr;
}

int px_readdir (void *pDir, char *pName, size_t nMax, int *pIsDir)
{
	CGuard Guard;
	FILINFO Info;
	if (f_readdir ((DIR *) pDir, &Info) != FR_OK || !Info.fname[0]) return 0;
	strncpy (pName, Info.fname, nMax - 1);
	pName[nMax - 1] = 0;
	*pIsDir = (Info.fattrib & AM_DIR) != 0;
	return 1;
}

void px_closedir (void *pDir) { CGuard Guard; f_closedir ((DIR *) pDir); free (pDir); }

}
