/* btport.h -- what bluetooth.c needs from the rest of the kernel */
#ifndef _btport_h
#define _btport_h
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#if RASPPI == 3
#define BT_PERI 0x3F000000ul
#else
#define BT_PERI 0xFE000000ul
#endif
void bt_service(int on);			/* core 0, often; on: options.bluetooth */
void bt_interrupt(void);			/* of UART0 */

uint64_t bt_micros(void);
void bt_critical(int enter);			/* interrupts of core 0 off and on */
void bt_take_uart(void);			/* the log no longer goes there, the interrupt is ours */
int  bt_gpio(uint32_t gpio, uint32_t state);	/* line of the firmware, as an output; 0: done */
uint32_t bt_uart_clock(void);
int  bt_load(const char *name, void *to, int max);	/* below sys/; size or -1 */
int  bt_save(const char *name, const void *from, int size);	/* 0: done */
void kprintf(const char *format, ...);
#ifdef __cplusplus
}
#endif
#endif
