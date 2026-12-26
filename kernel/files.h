//
// files.h -- the card: one thread at a time, and what happens beside the game
//
#ifndef _files_h
#define _files_h

void FilesLock (void);		// around everything of FatFs outside of files.cpp
void FilesUnlock (void);
void FilesSync (void);
void FilesThread (void *);	// core 3: loads the game into memory, writes the log
void FilesFlushLog (void);	// kernel.cpp

#endif
