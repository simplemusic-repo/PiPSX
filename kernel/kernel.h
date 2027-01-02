//
// kernel.h -- PiPSX: a PlayStation without an operating system on the Pi
//
#ifndef _kernel_h
#define _kernel_h

#include <circle/actled.h>
#include <circle/koptions.h>
#include <circle/devicenameservice.h>
#include <circle/serial.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/timer.h>
#include <circle/logger.h>
#include <circle/cputhrottle.h>
#include <circle/multicore.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbkeyboard.h>
#include <SDCard/emmc.h>
#include "logbuffer.h"
#include "display.h"
#include "audio.h"

class CKernel : public CMultiCoreSupport
{
public:
	CKernel (void);

	boolean Initialize (void);
	void MainLoop (void);			// core 0
	void ShowMenu (void);
	void Run (unsigned nCore) override;	// cores 1..3

	void Message (const char *pTitle, const char *pText);
	void ShowLog (const char *pTitle);
	static void Panic (void);
	void Info (char *pText, unsigned nSize);
	void FlushLog (void) { m_LogBuffer.Flush (); }
	CAudio &Audio (void) { return m_Audio; }
	CDisplayPC &Display (void) { return m_Display; }
	CLogBuffer &LogBuffer (void) { return m_LogBuffer; }
	CInterruptSystem &Interrupt (void) { return m_Interrupt; }
	void RestartPi (void);
	void PowerOff (void);
	static CKernel *Get (void) { return s_pThis; }

private:
	void FollowRate (void);
	void UpdateInput (void);
	static void KeyStatus (unsigned char ucModifiers, const unsigned char RawKeys[6]);
	static void KeyboardRemoved (CDevice *pDevice, void *pContext);

private:
	// do not change this order
	CActLED			m_ActLED;
	CKernelOptions		m_Options;
	CDeviceNameService	m_DeviceNameService;
	CCPUThrottle		m_CPUThrottle;
	CSerialDevice		m_Serial;
	CExceptionHandler	m_ExceptionHandler;
	CInterruptSystem	m_Interrupt;
	CTimer			m_Timer;
	CLogBuffer		m_LogBuffer;
	CLogger			m_Logger;
	CUSBHCIDevice		m_USBHCI;
	CEMMCDevice		m_EMMC;

	CDisplayPC		m_Display;
	CAudio			m_Audio;
	bool			m_bUSB;
	CUSBKeyboardDevice * volatile m_pKeyboard;

	static CKernel *s_pThis;
};

#endif
