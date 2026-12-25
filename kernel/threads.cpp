//
// threads.cpp
//
#include "threads.h"
#include "../core/pipsx.h"
#include <circle/logger.h>
#include <circle/alloc.h>
#include <circle/multicore.h>
#include <circle/spinlock.h>
#include <circle/timer.h>
#include <circle/util.h>

#define STACK_PSX	(4 * 1024 * 1024)
#define STACK_HELPER	(512 * 1024)

extern "C" void ThreadSwitch (void **ppOldSP, void *pNewSP);

struct TThread
{
	void *pSP;
	void *pTLS;			// tells the threads apart, for the locks of glue.c
	void (*pFunction) (void *);
	void *pParam;
	u8 *pStack;
	TThread *pNext;			// ring of one core
	volatile bool bDone, bDetached;
};

static TThread s_Idle[CORES];		// the core's own stack
static TThread *s_pCurrent[CORES];
static volatile unsigned s_nWaits[CORES];	// turns in a row in which nobody could go on
static unsigned s_nThreads[CORES];
static volatile u64 s_nIdle[CORES];		// us, so far
static CSpinLock s_Lock (TASK_LEVEL);

static inline void SetTLS (void *p) { asm volatile ("msr tpidr_el0, %0" : : "r" (p)); }

static void SwitchTo (unsigned nCore, TThread *pNew)
{
	TThread *pOld = s_pCurrent[nCore];
	if (pNew == pOld) return;
	s_pCurrent[nCore] = pNew;
	SetTLS (pNew->pTLS);
	ThreadSwitch (&pOld->pSP, pNew->pSP);
}

static void Entry (void)
{
	TThread *t = s_pCurrent[CMultiCoreSupport::ThisCore ()];
	(*t->pFunction) (t->pParam);
	t->bDone = true;
	DataSyncBarrier ();
	asm volatile ("sev");
	for (;;) px_yield ();		// is taken out of the ring by the idle loop
}

static TThread *NewThread (unsigned nCore, void (*pFunction) (void *), void *pParam, size_t nStack)
{
	TThread *t = (TThread *) malloc (sizeof (TThread));
	memset (t, 0, sizeof *t);
	t->pFunction = pFunction;
	t->pParam = pParam;
	t->pTLS = (void *) t;
	t->pStack = (u8 *) malloc (nStack);
	u64 *pSP = (u64 *) ((((uintptr) t->pStack + nStack - 64) & ~15ul) - 176);
	memset (pSP, 0, 176);
	pSP[11] = (u64) (uintptr) Entry;	// x30
	t->pSP = pSP;

	s_Lock.Acquire ();
	TThread *pIdle = &s_Idle[nCore];
	t->pNext = pIdle->pNext;
	DataMemBarrier ();
	pIdle->pNext = t;
	s_nThreads[nCore]++;
	s_Lock.Release ();
	DataSyncBarrier ();
	asm volatile ("sev");
	return t;
}

void ThreadsStart (void)
{
	for (unsigned i = 0; i < CORES; i++)
	{
		s_Idle[i].pTLS = &s_Idle[i];
		s_Idle[i].pNext = &s_Idle[i];
		s_pCurrent[i] = &s_Idle[i];
	}
	SetTLS (s_Idle[0].pTLS);
}

void ThreadsRun (unsigned nCore)
{
	SetTLS (s_Idle[nCore].pTLS);
	// wfe ends at the latest after about 40 us, for waits with a time limit
	u64 nControl;
	asm volatile ("mrs %0, cntkctl_el1" : "=r" (nControl));
	nControl = (nControl & ~0xFCul) | 10 << 4 | 1 << 2;
	asm volatile ("msr cntkctl_el1, %0" : : "r" (nControl));
	for (;;)
	{
		TThread *pIdle = &s_Idle[nCore];
		for (TThread *p = pIdle; p->pNext != pIdle; p = p->pNext)
		{
			TThread *t = p->pNext;
			if (!t->bDone || !t->bDetached) continue;
			s_Lock.Acquire ();
			bool bOK = p->pNext == t;
			if (bOK) { p->pNext = t->pNext; s_nThreads[nCore]--; }
			s_Lock.Release ();
			if (bOK) { free (t->pStack); free (t); }
			break;
		}
		if (s_nWaits[nCore] > s_nThreads[nCore])
		{
			u64 t = CTimer::GetClockTicks64 ();
			asm volatile ("wfe");
			s_nIdle[nCore] += CTimer::GetClockTicks64 () - t;
		}
		px_yield ();
	}
}

extern "C" {

// the next thread of this core gets its turn
void px_yield (void)
{
	unsigned nCore = CMultiCoreSupport::ThisCore ();
	if (nCore == 0) return;
	s_nWaits[nCore]++;
	SwitchTo (nCore, s_pCurrent[nCore]->pNext);
}

static inline void GoOn (void) { s_nWaits[CMultiCoreSupport::ThisCore ()] = 0; }

// something may have happened that others wait for
void px_wake (void) { DataSyncBarrier (); asm volatile ("sev"); }

// The others of this core get their turn; when nobody can go on, the core rests
// until px_wake () or for 40 us.
void px_wait (void)
{
	if (CMultiCoreSupport::ThisCore () == 0) asm volatile ("yield");
	else px_yield ();
}
void px_go (void) { GoOn (); }

void px_sleep_ms (unsigned ms)
{
	u64 nEnd = CTimer::GetClockTicks64 () + ms * 1000ull;
	while (CTimer::GetClockTicks64 () < nEnd) px_wait ();
	GoOn ();
}

u64 px_micros (void) { return CTimer::GetClockTicks64 (); }

// percent of the time since the last call; asked for by core 0 alone
int px_busy (unsigned nCore)
{
	static u64 s_nAsked[CORES], s_nWas[CORES];
	static int s_nResult[CORES];
	u64 t = CTimer::GetClockTicks64 (), n = s_nIdle[nCore];
	if (t - s_nAsked[nCore] < 500000) return s_nResult[nCore];
	int nIdle = (int) ((n - s_nWas[nCore]) * 100 / (t - s_nAsked[nCore]));
	s_nAsked[nCore] = t;
	s_nWas[nCore] = n;
	return s_nResult[nCore] = nIdle > 100 ? 0 : 100 - nIdle;
}

void *px_thread (void (*pFunction) (void *), void *pParam, unsigned nCore, const char *pName)
{
	px_log ("thread %s on core %u", pName, nCore);
	return NewThread (nCore, pFunction, pParam, nCore == PSX_CORE ? STACK_PSX : STACK_HELPER);
}

void px_thread_join (void *pThread)
{
	TThread *t = (TThread *) pThread;
	while (!t->bDone) px_wait ();
	GoOn ();
	t->bDetached = true;
}

}
