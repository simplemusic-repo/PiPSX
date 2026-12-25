//
// threads.h -- threads for the emulator. Core 0 has the devices, the menu and the
// picture on the monitor; core 1 the PlayStation, core 2 its GPU, core 3 its sound,
// disc and compiler (core/threads.c). On one core the threads take turns: each one
// goes on until it has to wait.
//
#ifndef _threads_h
#define _threads_h

#define PSX_CORE	1

void ThreadsStart (void);			// on core 0, before the other cores
void ThreadsRun (unsigned nCore);		// on cores 1..3, does not return

#endif
