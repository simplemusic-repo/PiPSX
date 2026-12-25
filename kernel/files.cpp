//
// files.cpp -- files of the data partition for the emulator core
//
#include "../core/pipsx.h"
#include <circle/alloc.h>
#include <circle/logger.h>
#include <circle/spinlock.h>
#include <circle/string.h>
#include <circle/util.h>
#include <fatfs/ff.h>

#define FILES	64
#define MAP	1024		// words of the cluster map of a big file

struct TFile { FIL File; bool bUsed, bDirty; DWORD *pMap; };
static TFile *s_pFile[FILES];
static CSpinLock s_Lock (TASK_LEVEL);

// FatFs is used by one core at a time
void FilesLock (void) { s_Lock.Acquire (); }	// for net/fat.cpp
void FilesUnlock (void) { s_Lock.Release (); }
struct CGuard { CGuard (void) { s_Lock.Acquire (); } ~CGuard (void) { s_Lock.Release (); } };

static const char *Path (const char *p, CString *pBuffer)
{
	if (strncmp (p, "SD:", 3) == 0) pBuffer->Format ("%s", p);
	else pBuffer->Format ("SD:/%s", p[0] == '/' ? p + 1 : p);
	return *pBuffer;
}

// seeking in a big file without following its cluster chain every time
static void MakeMap (TFile *f)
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

static void DropMap (TFile *f)
{
	f->File.cltbl = nullptr;
	free (f->pMap);
	f->pMap = nullptr;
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
		f->bUsed = true;
		return i;
	}
	return -1;
}

int px_close (int fd)
{
	CGuard Guard;
	TFile *f = s_pFile[fd];
	bool bOK = f_close (&f->File) == FR_OK;
	DropMap (f);
	f->bUsed = false;
	return bOK ? 0 : -1;
}

s64 px_size (int fd) { return f_size (&s_pFile[fd]->File); }

s64 px_seek (int fd, s64 nPos)
{
	TFile *f = s_pFile[fd];
	if ((s64) f_tell (&f->File) == nPos) return nPos;
	CGuard Guard;
	if (nPos > (s64) f_size (&f->File)) DropMap (f);
	if (f_lseek (&f->File, nPos) != FR_OK) return -1;
	return f_tell (&f->File);
}

long px_read (int fd, void *pBuffer, size_t n)
{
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
