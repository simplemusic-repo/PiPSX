/* update.h -- from Pi4000: System > Update in the menu (update.c). The menu
 * asks and shows, the main loop works. SPDX-License-Identifier: MIT */
#ifndef BM_UPDATE_H
#define BM_UPDATE_H

enum { BM_UPD_IDLE,        /* not asked yet */
       BM_UPD_CHECK,       /* asking GitHub */
       BM_UPD_NONE,        /* this is the newest */
       BM_UPD_NEW,         /* there is a newer one: bm_upd_version(), the lines */
       BM_UPD_FULL,        /* ... which needs the full image */
       BM_UPD_FAILED,      /* bm_upd_error(); the card is as it was */
       /* from here on nothing else may happen (bm_upd_busy) */
       BM_UPD_QUIET,       /* what is not on the card yet is written */
       BM_UPD_LOAD,        /* these two with bm_upd_percent() */
       BM_UPD_INSTALL,
       BM_UPD_DONE };      /* waits for "restart: yes" */

enum { BM_UPDE_WLAN = 1, BM_UPDE_NET, BM_UPDE_TLS, BM_UPDE_HTTP, BM_UPDE_MEM, BM_UPDE_CARD, BM_UPDE_CLOCK,
       BM_UPDE_BROKEN, BM_UPDE_SPACE, BM_UPDE_HALF };

#ifdef __cplusplus
extern "C" {
#endif
int  bm_upd_state(void);
int  bm_upd_busy(void);
int  bm_upd_percent(void);
int  bm_upd_error(void);
int  bm_upd_going_back(void);              /* it is the version before that is being put back */
const char *bm_upd_version(void);          /* "0.47" */
const char *bm_upd_previous(void);         /* the version that can be put back, "" none */
int  bm_upd_settings_lost(void);           /* the settings have to be made again after it */
/* what is new, ready for the screen: line i, NULL after the last. Its first
   character is its kind: 'V' a version, 'H' a heading, '-' a point */
const char *bm_upd_line(int i);

void bm_upd_ask_check(void);
void bm_upd_ask_start(void);
void bm_upd_ask_back(void);
void bm_upd_ask_restart(void);
void bm_upd_service(void);                 /* the main loop */
#ifdef __cplusplus
}
#endif
#endif
