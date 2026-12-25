//
// main.cpp
//
#include "kernel.h"
#include <circle/startup.h>

int main (void)
{
	static CKernel Kernel;		// static: large, and never destroyed
	if (Kernel.Initialize ()) Kernel.MainLoop ();
	halt ();
	return EXIT_HALT;
}
