/*
 * port.h - the ONLY hardware interface the portable core may use (handoff 5.1).
 *
 * Every function has two implementations:
 *   port/sim/port_sim.c     - PC: flash is a RAM array, power cuts are injected
 *   port/stm32/port_stm32.c - board: real flash controller, IWDG, USART2, DWT
 */
#ifndef PORT_H
#define PORT_H

#include <stdint.h>

/* Erase one flash sector (all bytes become 0xFF). Returns 0 on success.
 * Sectors 0..2 (bootloader) are always refused. */
int port_flash_erase_sector(uint32_t sector_id);

/* Program 'len' bytes at 'addr'. addr and len must be multiples of 4 and the
 * target words must be erased. Returns 0 on success. */
int port_flash_write(uint32_t addr, const void *data, uint32_t len);

/* Read-only pointer to flash contents (flash is memory-mapped on STM32). */
const uint8_t *port_flash_ptr(uint32_t addr);

void     port_wdg_start(void);          /* start IWDG; it can never be stopped */
void     port_wdg_feed(void);
uint32_t port_time_us(void);            /* free-running microsecond clock      */
void     port_log(const char *fmt, ...);/* one line of text to UART / stdout   */
void     port_reset(void);              /* software reset                      */
void     port_jump(uint32_t vtor_addr); /* start the application at this VTOR  */
uint32_t port_reset_reason(void);       /* bitmask of PORT_RESET_* below       */

#define PORT_RESET_UNKNOWN   0u
#define PORT_RESET_POWER_ON  (1u << 0)
#define PORT_RESET_PIN       (1u << 1)
#define PORT_RESET_IWDG      (1u << 2)
#define PORT_RESET_SOFTWARE  (1u << 3)
#define PORT_RESET_BROWNOUT  (1u << 4)
#define PORT_RESET_WWDG      (1u << 5)
#define PORT_RESET_LOWPOWER  (1u << 6)

#endif /* PORT_H */
