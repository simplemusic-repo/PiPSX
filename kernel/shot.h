//
// shot.h -- screenshots: the picture of the PC as scr/BildNNN.png
//
#ifndef _shot_h
#define _shot_h

#include "display.h"

void ShotTake (CDisplayPC &rDisplay);	// core 0; a helper core writes the file
const char *ShotMessage (void);		// for the corner of the screen, "" after three seconds

#endif
