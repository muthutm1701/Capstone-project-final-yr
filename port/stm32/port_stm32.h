#ifndef PORT_STM32_H
#define PORT_STM32_H

/* Call once after HAL_Init() + clock setup: latches and clears the reset
 * flags (RCC_CSR) and starts the DWT cycle counter used by port_time_us(). */
void port_stm32_init(void);

#endif
