//
// fat.cpp -- the files of the card for the network: fat.h on FatFs
//
// Paths come as "pipsx/hdd/x.img", names in Latin-1. One file stays open, so that
// a copy does not open it again for every piece.
//
#include "net.h"
extern "C" {
#include "fat.h"
}
#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/string.h>
#include <circle/timer.h>
#include <circle/util.h>
#include <fatfs/ff.h>
#include <stdarg.h>
#include "../../core/menu.h"

void FilesLock (void);
void FilesUnlock (void);
struct CFiles { CFiles (void) { FilesLock (); } ~CFiles (void) { FilesUnlock (); } };

extern "C" int px_folder_mounts;
extern "C" { static void Remember (const char *pPath); }
static FIL s_File;
static char s_Open[420];			// "": none
static bool s_bWrite;
static bool s_bChanged;				// somebody put, moved or deleted files over the network
static unsigned s_nChanged;			// when
static void Changed (void) { s_bChanged = true; s_nChanged = CTimer::GetClockTicks (); }

static void CloseFile (void) { if (s_Open[0]) { f_close (&s_File); s_Open[0] = 0; } }

// "pipsx/hdd/x" in Latin-1 -> "SD:/hdd/x" as FatFs has it
static bool Name (const char *pPath, char *pOut, size_t nMax)
{
	if (strncmp (pPath, "pipsx", 5) != 0) return false;
	pPath += 5;
	strcpy (pOut, "SD:");
	size_t n = 3;
	if (!*pPath) { strcpy (pOut + 3, "/"); return true; }
	for (; *pPath; pPath++)
	{
		if (n + 2 > nMax) return false;
		u8 c = *pPath;
		if (c >= 0x80) { WCHAR w = ff_uni2oem (c, FF_CODE_PAGE); if (!w || w > 0xFF) return false; c = (u8) w; }
		pOut[n++] = c;
	}
	pOut[n] = 0;
	return true;
}

static void Fill (bm_file_t *f, const FILINFO *pInfo)
{
	unsigned n = 0;
	for (const char *p = pInfo->fname; *p && n < sizeof f->name - 1; p++)
	{
		u8 c = *p;
		if (c >= 0x80) { WCHAR w = ff_oem2uni (c, FF_CODE_PAGE); c = w && w < 0x100 ? (u8) w : '_'; }
		f->name[n++] = c;
	}
	f->name[n] = 0;
	f->size = pInfo->fsize;
	f->clus = pInfo->fsize ? 2 : 0;
	f->is_dir = (pInfo->fattrib & AM_DIR) != 0;
	f->attr = pInfo->fattrib;
	f->mtime = (u32) pInfo->fdate << 16 | pInfo->ftime;
}

static int Error (FRESULT r)
{
	switch (r)
	{
	case FR_OK:		return 0;
	case FR_NO_FILE:
	case FR_NO_PATH:	return BM_FAT_E_NOTFOUND;
	case FR_EXIST:		return BM_FAT_E_EXISTS;
	case FR_INVALID_NAME:	return BM_FAT_E_NAME;
	case FR_DENIED:		return BM_FAT_E_FULL;
	default:		return BM_FAT_E_IO;
	}
}

static int Use (const bm_file_t *f, bool bWrite)
{
	if (strcmp (s_Open, f->path) == 0 && (s_bWrite || !bWrite)) return 0;
	CloseFile ();
	static char Path[420];
	if (!Name (f->path, Path, sizeof Path)) return BM_FAT_E_NAME;
	FRESULT r = f_open (&s_File, Path, FA_READ | (bWrite ? FA_WRITE : 0) | FA_OPEN_EXISTING);
	if (r != FR_OK) return Error (r);
	strcpy (s_Open, f->path);
	s_bWrite = bWrite;
	return 0;
}

extern "C" {

int bm_fat_is_exfat (void) { return 0; }	// "no": then nobody asks for bm_fat_alloc_run ()
int bm_fat_alloc_run (bm_file_t *, uint64_t, uint32_t) { return BM_FAT_E_FULL; }

// now and then: what was written is safe, and the PC can have the file
void net_files_idle (void) { if (s_Open[0]) { CFiles Files; CloseFile (); } }

int bm_fat_find (const char *pPath, bm_file_t *f)
{
	CFiles Files;
	static char Path[420];
	memset (f, 0, sizeof *f);
	if (strlen (pPath) >= sizeof f->path || !Name (pPath, Path, sizeof Path)) return BM_FAT_E_NAME;
	strcpy (f->path, pPath);
	if (strcmp (Path, "SD:/") == 0) { f->is_dir = 1; return 0; }
	if (strcmp (s_Open, pPath) == 0) f_sync (&s_File);		// its size
	FILINFO Info;
	FRESULT r = f_stat (Path, &Info);
	if (r != FR_OK) return Error (r);
	Fill (f, &Info);
	return 0;
}

int bm_fat_list (const char *pPath, int (*pCallback) (const bm_file_t *, void *), void *pContext)
{
	static char Path[420];
	static bm_file_t f;
	DIR Dir;
	int n = 0;
	FilesLock ();
	if (s_Open[0]) f_sync (&s_File);
	FRESULT r = Name (pPath, Path, sizeof Path) ? f_opendir (&Dir, Path) : FR_INVALID_NAME;
	FilesUnlock ();
	if (r != FR_OK) return Error (r);
	for (;;)
	{
		FILINFO Info;
		FilesLock ();
		r = f_readdir (&Dir, &Info);
		FilesUnlock ();
		if (r != FR_OK || !Info.fname[0]) break;
		memset (&f, 0, sizeof f);
		Fill (&f, &Info);
		n++;
		if ((*pCallback) (&f, pContext)) break;
	}
	CFiles Files;
	f_closedir (&Dir);
	return n;
}

int bm_fat_read_at (const bm_file_t *f, uint64_t nOffset, void *pBuffer, uint32_t n)
{
	CFiles Files;
	int nError = Use (f, false);
	if (nError) return nError;
	UINT nDone;
	if (nOffset >= f_size (&s_File)) return 0;
	if (f_lseek (&s_File, nOffset) != FR_OK || f_read (&s_File, pBuffer, n, &nDone) != FR_OK) { CloseFile (); return BM_FAT_E_IO; }
	return (int) nDone;
}

int bm_fat_read (const bm_file_t *f, void *pBuffer, uint32_t nMax) { return bm_fat_read_at (f, 0, pBuffer, nMax); }

int bm_fat_write_at (bm_file_t *f, uint64_t nOffset, const void *pData, uint32_t n)
{
	CFiles Files;
	int nError = Use (f, true);
	if (nError) return nError;
	static const u8 Zeros[4096] = { 0 };
	UINT nDone;
	while (f_size (&s_File) < nOffset)			// a gap reads as zeros
	{
		FSIZE_t nGap = nOffset - f_size (&s_File);
		if (f_lseek (&s_File, f_size (&s_File)) != FR_OK) return BM_FAT_E_IO;
		if (f_write (&s_File, Zeros, nGap > sizeof Zeros ? sizeof Zeros : (UINT) nGap, &nDone) != FR_OK) return BM_FAT_E_IO;
		if (!nDone) return BM_FAT_E_FULL;
	}
	if (f_lseek (&s_File, nOffset) != FR_OK) return BM_FAT_E_IO;
	while (n)
	{
		UINT nPart = pData ? n : n > sizeof Zeros ? sizeof Zeros : n;
		if (f_write (&s_File, pData ? pData : Zeros, nPart, &nDone) != FR_OK) { CloseFile (); return BM_FAT_E_IO; }
		if (nDone != nPart) return BM_FAT_E_FULL;
		n -= nPart;
	}
	f->size = f_size (&s_File);
	f->clus = f->size ? 2 : 0;
	Changed ();
	return 0;
}

// longer: only the room, as DOS would do it. The Explorer tells the size of a new
// file before it sends the data, so writing zeros would mean everything twice.
int bm_fat_truncate (bm_file_t *f, uint64_t nSize)
{
	CFiles Files;
	int nError = Use (f, true);
	if (nError) return nError;
	if (f_lseek (&s_File, nSize) != FR_OK) return BM_FAT_E_IO;
	if (f_tell (&s_File) != nSize) return BM_FAT_E_FULL;
	if (nSize < f_size (&s_File) && f_truncate (&s_File) != FR_OK) return BM_FAT_E_IO;
	f->size = nSize;
	f->clus = nSize ? 2 : 0;
	return 0;
}

int bm_fat_create (const char *pDir, const char *pName, int bDir, bm_file_t *pOut)
{
	static char Full[420], Path[420];
	if (strlen (pDir) + strlen (pName) + 2 > sizeof pOut->path) return BM_FAT_E_NAME;
	strcpy (Full, pDir);
	strcat (Full, "/");
	strcat (Full, pName);
	{
		CFiles Files;
		if (!Name (Full, Path, sizeof Path)) return BM_FAT_E_NAME;
		CloseFile ();
		FRESULT r;
		if (bDir) r = f_mkdir (Path);
		else if ((r = f_open (&s_File, Path, FA_WRITE | FA_READ | FA_CREATE_NEW)) == FR_OK) r = f_close (&s_File);
		if (r != FR_OK) return Error (r);
	}
	Remember (Full + 6);
	Changed ();
	return bm_fat_find (Full, pOut);
}

int bm_fat_delete (const char *pPath)
{
	CFiles Files;
	static char Path[420];
	if (!Name (pPath, Path, sizeof Path)) return BM_FAT_E_NAME;
	CloseFile ();
	FILINFO Info;
	FRESULT r = f_stat (Path, &Info);
	if (r == FR_OK) r = f_unlink (Path);
	if (r == FR_OK) Changed ();
	return r == FR_DENIED && Info.fattrib & AM_DIR ? BM_FAT_E_NOTEMPTY : Error (r);
}

int bm_fat_rename (const char *pFrom, const char *pToDir, const char *pName)
{
	CFiles Files;
	static char To[420], From[420], Path[420];
	if (strlen (pToDir) + strlen (pName) + 2 > sizeof To) return BM_FAT_E_NAME;
	strcpy (To, pToDir);
	strcat (To, "/");
	strcat (To, pName);
	if (!Name (pFrom, From, sizeof From) || !Name (To, Path, sizeof Path)) return BM_FAT_E_NAME;
	CloseFile ();
	FRESULT r = f_rename (From, Path);
	if (r == FR_OK) { Remember (To + 6); Changed (); }
	return Error (r);
}

int bm_fat_space (uint64_t *pTotal, uint64_t *pFree)
{
	CFiles Files;
	DWORD nFree;
	FATFS *pFS;
	if (f_getfree ("SD:", &nFree, &pFS) != FR_OK) return BM_FAT_E_IO;
	*pTotal = (u64) (pFS->n_fatent - 2) * pFS->csize * 512;
	*pFree = (u64) nFree * pFS->csize * 512;
	return 0;
}

// ---------------- the rest ----------------

// once for each time something changed and it has been quiet since: the list of games is read again
extern "C" int px_net_changed (void)
{
	if (!s_bChanged || CTimer::GetClockTicks () - s_nChanged < 2500000) return 0;
	s_bChanged = false;
	return 1;
}

int net_english (void) { return options.language; }
uint32_t net_emmc_clock (void) { return CMachineInfo::Get ()->GetClockRate (CLOCK_ID_EMMC); }

// A folder that is a disk of the PC was read when the PC started. New files may be
// added (DOS sees them after its next start), the ones it knows must stay as they are.
static u32 s_New[1024];
static unsigned s_nNew;
static int s_nMounts;

static u32 Hash (const char *p)
{
	u32 h = 2166136261u;
	for (; *p; p++) { u8 c = *p; if (c >= 'A' && c <= 'Z') c += 32; h = (h ^ c) * 16777619u; }
	return h ? h : 1;
}

static void Remember (const char *pPath)	// without "pipsx/"
{
	if (s_nMounts != px_folder_mounts) { memset (s_New, 0, sizeof s_New); s_nMounts = px_folder_mounts; }
	s_New[s_nNew++ % 1024] = Hash (pPath);
}

int net_in_use (const char *pPath)
{
	int n = px_in_use (pPath);
	if (n != 2 || s_nMounts != px_folder_mounts) return n;
	u32 h = Hash (pPath);
	for (u32 v : s_New) if (v == h) return 0;
	return n;
}

static bool s_bClock;
uint32_t px_unix (void) { return s_bClock ? CTimer::Get ()->GetLocalTime () : 0; }

void net_clock (uint64_t nUTC, int nMinutes)
{
	s_bClock = true;
	CTimer::Get ()->SetTimeZone (nMinutes);
	CTimer::Get ()->SetTime ((unsigned) nUTC, FALSE);
}

#ifndef BM_NET_HOST_TEST
int snprintf (char *pTo, size_t nSize, const char *pFormat, ...)
{
	CString Text;
	va_list Args;
	va_start (Args, pFormat);
	Text.FormatV (pFormat, Args);
	va_end (Args);
	size_t n = Text.GetLength ();
	if (nSize) { size_t m = n < nSize ? n : nSize - 1; memcpy (pTo, (const char *) Text, m); pTo[m] = 0; }
	return (int) n;
}

char *strrchr (const char *s, int c)
{
	const char *p = nullptr;
	do if (*s == (char) c) p = s; while (*s++);
	return (char *) p;
}

long strtol (const char *s, char **pEnd, int nBase)
{
	while (*s == ' ' || *s == '\t') s++;
	bool bNegative = *s == '-';
	if (*s == '-' || *s == '+') s++;
	if ((nBase == 0 || nBase == 16) && s[0] == '0' && (s[1] | 32) == 'x') { s += 2; nBase = 16; }
	else if (nBase == 0) nBase = s[0] == '0' ? 8 : 10;
	long n = 0;
	for (;; s++)
	{
		int d = *s >= '0' && *s <= '9' ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'z' ? (*s | 32) - 'a' + 10 : 99;
		if (d >= nBase) break;
		n = n * nBase + d;
	}
	if (pEnd) *pEnd = (char *) s;
	return bNegative ? -n : n;
}

#endif

}
