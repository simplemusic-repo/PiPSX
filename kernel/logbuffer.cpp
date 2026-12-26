//
// logbuffer.cpp
//
#include "logbuffer.h"
#include "files.h"
#include <circle/util.h>
#include <fatfs/ff.h>

#define LOG_FILE	"SD:/sys/log.txt"

CLogBuffer::CLogBuffer (CDevice *pSerial)
:	m_pSerial (pSerial),
	m_Lock (IRQ_LEVEL),
	m_bFile (false),
	m_nUsed (0),
	m_nWritten (0)
{
}

int CLogBuffer::Write (const void *pBuffer, size_t nCount)
{
	m_Lock.Acquire ();
	if (m_nUsed + nCount <= sizeof m_Buffer)	// full: the beginning matters more
	{
		memcpy (m_Buffer + m_nUsed, pBuffer, nCount);
		m_nUsed += nCount;
	}
	m_Lock.Release ();
	if (m_pSerial) m_pSerial->Write (pBuffer, nCount);
	return (int) nCount;
}

void CLogBuffer::EnableFile (void)
{
	FILINFO Info;
	m_bFile = f_stat (LOG_FILE, &Info) == FR_OK;
	if (!m_bFile) return;
	FIL File;
	if (f_open (&File, LOG_FILE, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) f_close (&File);
	Flush ();
}

void CLogBuffer::Flush (void)
{
	unsigned nUsed = m_nUsed;
	if (!m_bFile || nUsed == m_nWritten) return;
	FilesLock ();
	nUsed = m_nUsed;
	FIL File;
	if (f_open (&File, LOG_FILE, FA_WRITE | FA_OPEN_APPEND) != FR_OK) { FilesUnlock (); return; }
	UINT nDone;
	if (f_size (&File) > 16 * 1024 * 1024) { f_close (&File); m_bFile = false; FilesUnlock (); return; }
	f_write (&File, m_Buffer + m_nWritten, nUsed - m_nWritten, &nDone);
	f_close (&File);
	m_nWritten = nUsed;

	if (nUsed < sizeof m_Buffer / 2) { FilesUnlock (); return; }	// on the card: make room, keep the end for GetTail
	m_Lock.Acquire ();
	unsigned nKeep = m_nUsed - nUsed + 8192;
	memmove (m_Buffer, m_Buffer + m_nUsed - nKeep, nKeep);
	m_nUsed = nKeep;
	m_nWritten = 8192;
	m_Lock.Release ();
	FilesUnlock ();
}

void CLogBuffer::GetTail (char *pText, unsigned nSize, unsigned nLines)
{
	static char Lines[32][76];
	unsigned nLine = 0, x = 0, nFrom = m_nUsed > 6000 ? m_nUsed - 6000 : 0;
	for (unsigned i = nFrom; i < m_nUsed; i++)
	{
		char c = m_Buffer[i];
		if (c == 27) { while (i < m_nUsed && m_Buffer[i] != 'm') i++; continue; }	// colours
		if (c == '\r') continue;
		if (c == '\n' || x == 74)
		{
			if (x) { Lines[nLine % 32][x] = 0; nLine++; }
			x = 0;
			if (c == '\n') continue;
		}
		Lines[nLine % 32][x++] = c;
	}
	if (x) { Lines[nLine % 32][x] = 0; nLine++; }
	unsigned n = 0;
	for (unsigned i = nLine > nLines ? nLine - nLines : 0; i < nLine; i++)
		for (const char *p = Lines[i % 32]; n + 2 < nSize; p++)
		{
			if (!*p) { pText[n++] = '\n'; break; }
			pText[n++] = *p;
		}
	pText[n] = 0;
}
