/*
 * board.h - NUCLEO-F446RE board support shared by the bootloader and the app.
 *
 * Pins (UM1724, Nucleo-64 user manual - verify on your board revision):
 *   LD2 green LED   PA5   (Arduino D13)
 *   B1 user button  PC13  (reads 0 while pressed)
 *   USART2 TX/RX    PA2 / PA3, AF7 -> ST-LINK virtual COM port
 *   Trace pin       PA8   (Arduino D7) high while a flash erase/write runs;
 *                         optional, lets the power-cut tester aim at flash ops
 */
#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

#ifndef BOARD_SYSCLK_MHZ
#define BOARD_SYSCLK_MHZ 180     /* 180 (HSI + PLL + over-drive) or 16 (HSI only) */
#endif

#define BOARD_UART_BAUD  115200u
#define BOARD_RX_SIZE    2048u   /* must be a power of two */

void board_clock_init(void);
void board_gpio_init(void);
void board_uart_init(uint32_t baud);

void board_led_set(int on);
void board_led_toggle(void);
int  board_button_pressed(void);
void board_trace(int on);

/* USART2: blocking TX, interrupt-driven RX into a ring buffer. */
void     board_uart_write(const void *data, uint32_t len);
void     board_uart_flush(void);            /* wait until the last bit left */
int      board_uart_getc(uint8_t *c);       /* 1 = got a byte, 0 = empty    */
uint32_t board_uart_rx_dropped(void);       /* overruns + ring overflows    */

/* Optional locking around UART output (weak no-ops; the RTOS app overrides). */
void board_uart_lock(void);
void board_uart_unlock(void);

void board_fatal(void) __attribute__((noreturn));

#endif
