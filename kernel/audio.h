//
// audio.h -- sound of the PC over HDMI, the jack or a USB sound card
//
#ifndef _audio_h
#define _audio_h

#include <circle/interrupt.h>
#include <circle/sound/soundbasedevice.h>

class CAudio
{
public:
	CAudio (void);
	void Init (CInterruptSystem *pInterrupt) { m_pInterrupt = pInterrupt; }	// without: no sound
	void SetVolume (unsigned n) { m_nVolume = n; }	// 0..10
	void Update (unsigned nOutput);		// SND_ of menu.h; core 0, often
	void TestTone (void) { m_nTone = m_nRate; }
	const char *State (bool bEnglish);	// what plays, or why nothing does

private:
	enum TWhere { Nothing, HDMI, Jack, USB };
	void Choose (unsigned nOutput);
	bool StartBuiltIn (TWhere Where);
	bool StartUSB (void);
	CInterruptSystem *m_pInterrupt;
	CSoundBaseDevice *m_pSound;		// the one that plays
	CSoundBaseDevice *m_pBuiltIn[2];	// HDMI, jack: are kept once made
	bool m_bFailed[2];
	CSoundBaseDevice *m_pUSB;
	TWhere m_Where;
	unsigned m_nOutput, m_nRate, m_nVolume;
	unsigned m_nTone, m_nTonePhase;
	bool m_bUSBFailed;
};

#endif
