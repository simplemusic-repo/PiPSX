#ifndef PX_HDMI_H
#define PX_HDMI_H
#ifdef __cplusplus
extern "C" {
#endif
enum { RATE_AUTO, RATE_50, RATE_60, RATE_70, RATE_75, RATE_COUNT };      /* options.rate */
/* The lines for the firmware (hdmi.txt) that give w x h at this rate. blocks: how many
   blocks of 128 bytes the monitor has sent. 1: the monitor says it can do that. 2: it does not,
   but one may try. 0: not possible. */
int hdmi_lines(const unsigned char *edid, int blocks, int w, int h, int rate, char *out, unsigned size);
/* the lowest picture rate and line rate (kHz) the monitor says it can do; 50 and 30 if it says nothing */
int hdmi_lowest(const unsigned char *edid, int blocks, int *khz);
#ifdef __cplusplus
}
#endif
#endif
