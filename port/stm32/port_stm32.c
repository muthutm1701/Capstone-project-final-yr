/*
 * port_stm32.c - STM32F446RE implementation of port.h.
 *
 * Every register / HAL name here was checked by compiling against CMSIS
 * stm32f446xx.h and STM32F4 HAL v1.8.6. Behaviour notes reference RM0390
 * (reference manual) and PM0214 (Cortex-M4 programming manual).
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "stm32f4xx_hal.h"
#include "port.h"
#include "port_stm32.h"
#include "sb_config.h"
#include "board.h"

/* IWDG timeout = 4 * 2^PR * (RLR + 1) / f_LSI. With prescaler /64 and the
 * maximum reload 4095: 64 * 4096 / 32 kHz = 8.2 s nominal. The LSI is not
 * accurate (see datasheet DS10693), so the real timeout varies; it must stay
 * longer than the worst-case 128 KB sector erase (DS10693 "Flash memory
 * programming" table), during which the CPU is stalled and cannot feed it. */
#ifndef SB_IWDG_PRESCALER
#define SB_IWDG_PRESCALER IWDG_PRESCALER_64
#endif
#ifndef SB_IWDG_RELOAD
#define SB_IWDG_RELOAD    4095u
#endif

static IWDG_HandleTypeDef s_iwdg;
static int                s_wdg_on;
static uint32_t           s_reset_flags;
static uint32_t           s_last_cyc;
static uint64_t           s_acc_cyc;

void port_stm32_init(void)
{
    uint32_t csr = RCC->CSR;

    s_reset_flags = 0;
    if (csr & RCC_CSR_PORRSTF)  s_reset_flags |= PORT_RESET_POWER_ON;
    if (csr & RCC_CSR_PINRSTF)  s_reset_flags |= PORT_RESET_PIN;
    if (csr & RCC_CSR_IWDGRSTF) s_reset_flags |= PORT_RESET_IWDG;
    if (csr & RCC_CSR_SFTRSTF)  s_reset_flags |= PORT_RESET_SOFTWARE;
    if (csr & RCC_CSR_BORRSTF)  s_reset_flags |= PORT_RESET_BROWNOUT;
    if (csr & RCC_CSR_WWDGRSTF) s_reset_flags |= PORT_RESET_WWDG;
    if (csr & RCC_CSR_LPWRRSTF) s_reset_flags |= PORT_RESET_LOWPOWER;
    RCC->CSR |= RCC_CSR_RMVF;            /* clear, so the next reset is reported alone */

    /* DWT cycle counter (PM0214 / ARMv7-M ARM): enable trace, zero, start */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_last_cyc = 0;
    s_acc_cyc = 0;
}

/* After programming, drop anything the ART accelerator cached from the old
 * (erased) contents, the same sequence the HAL uses after an erase. */
static void flush_flash_caches(void)
{
    if (FLASH->ACR & FLASH_ACR_ICEN) {
        __HAL_FLASH_INSTRUCTION_CACHE_DISABLE();
        __HAL_FLASH_INSTRUCTION_CACHE_RESET();
        __HAL_FLASH_INSTRUCTION_CACHE_ENABLE();
    }
    if (FLASH->ACR & FLASH_ACR_DCEN) {
        __HAL_FLASH_DATA_CACHE_DISABLE();
        __HAL_FLASH_DATA_CACHE_RESET();
        __HAL_FLASH_DATA_CACHE_ENABLE();
    }
}

static void clear_flash_errors(void)
{
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR |
                           FLASH_FLAG_RDERR);
}

int port_flash_erase_sector(uint32_t sector_id)
{
    FLASH_EraseInitTypeDef e = { 0 };
    uint32_t bad_sector = 0;
    HAL_StatusTypeDef st;

    if (sector_id <= SB_BOOT_LAST_SECTOR || sector_id >= SB_FLASH_SECTORS)
        return -1;                       /* never erase the bootloader */

    e.TypeErase = FLASH_TYPEERASE_SECTORS;
    e.Banks = FLASH_BANK_1;
    e.Sector = sector_id;
    e.NbSectors = 1;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;   /* 2.7-3.6 V: 32-bit parallelism */

    /* Single-bank flash: while the sector erases, every instruction fetch from
     * flash stalls - the whole CPU stops (up to seconds for 128 KB). Feed the
     * watchdog right before so the full timeout is available. */
    port_wdg_feed();
    HAL_FLASH_Unlock();
    clear_flash_errors();
    board_trace(1);
    st = HAL_FLASHEx_Erase(&e, &bad_sector);   /* bad_sector = 0xFFFFFFFF on success */
    board_trace(0);
    HAL_FLASH_Lock();
    port_wdg_feed();
    return (st == HAL_OK && bad_sector == 0xFFFFFFFFu) ? 0 : -1;
}

int port_flash_write(uint32_t addr, const void *data, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)data;
    int rc = 0;

    if ((addr & 3u) || (len & 3u))
        return -1;
    if (addr < SB_BOOT_BASE + SB_BOOT_SIZE || addr + len < addr ||
        addr + len > SB_FLASH_BASE + SB_FLASH_SIZE)
        return -1;                       /* bootloader region is read-only */

    HAL_FLASH_Unlock();
    clear_flash_errors();
    board_trace(1);
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t w;
        memcpy(&w, src + i, 4);          /* source may be unaligned (UART buffer) */
        /* same rule as the simulator: only program erased words */
        if (*(volatile const uint32_t *)(addr + i) != 0xFFFFFFFFu) {
            rc = -1;
            break;
        }
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + i, w) != HAL_OK) {
            rc = -1;
            break;
        }
    }
    board_trace(0);
    HAL_FLASH_Lock();
    flush_flash_caches();
    if (rc == 0 && memcmp((const void *)addr, data, len) != 0)
        rc = -1;                         /* read-back check */
    return rc;
}

const uint8_t *port_flash_ptr(uint32_t addr)
{
    return (const uint8_t *)addr;        /* flash is memory-mapped */
}

void port_wdg_start(void)
{
    s_iwdg.Instance = IWDG;
    s_iwdg.Init.Prescaler = SB_IWDG_PRESCALER;
    s_iwdg.Init.Reload = SB_IWDG_RELOAD;
    if (HAL_IWDG_Init(&s_iwdg) == HAL_OK)   /* starts it; it can never be stopped */
        s_wdg_on = 1;
}

void port_wdg_feed(void)
{
    if (s_wdg_on)
        HAL_IWDG_Refresh(&s_iwdg);
}

/* DWT->CYCCNT wraps every 2^32 cycles (~23.8 s at 180 MHz); accumulate into
 * 64 bits so durations stay correct as long as we are called at least that
 * often. */
uint32_t port_time_us(void)
{
    uint32_t now = DWT->CYCCNT;
    uint32_t mhz = SystemCoreClock / 1000000u;
    s_acc_cyc += (uint32_t)(now - s_last_cyc);
    s_last_cyc = now;
    return (uint32_t)(s_acc_cyc / (mhz ? mhz : 1u));
}

/* One log line; '\n' becomes "\r\n" for serial terminals. */
void port_log(const char *fmt, ...)
{
    char buf[192];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof buf)
        n = (int)sizeof buf - 1;

    board_uart_lock();
    for (int i = 0; i < n; i++) {
        if (buf[i] == '\n')
            board_uart_write("\r", 1);
        board_uart_write(&buf[i], 1);
    }
    board_uart_unlock();
}

void port_reset(void)
{
    board_uart_flush();
    NVIC_SystemReset();
}

uint32_t port_reset_reason(void)
{
    return s_reset_flags;
}

/*
 * Start the application whose vector table is at 'vtor' (PM0214: VTOR, MSP).
 * Word 0 of the table = initial stack pointer, word 1 = Reset_Handler.
 * Returns only if the table looks invalid.
 */
void port_jump(uint32_t vtor)
{
    uint32_t sp = *(volatile const uint32_t *)(vtor + 0u);
    uint32_t entry = *(volatile const uint32_t *)(vtor + 4u);

    if (sp <= 0x20000000u || sp > 0x20020000u)     /* must point into the 128 KB SRAM */
        return;
    if ((entry & 1u) == 0u)                         /* Cortex-M runs Thumb code only */
        return;

    board_uart_flush();         /* let the last log line leave the UART */

    /* Undo everything the bootloader set up so the app starts like after a
     * reset. Done while interrupts are still enabled because the HAL uses
     * SysTick-based timeouts inside these calls. */
    HAL_RCC_DeInit();           /* back to HSI 16 MHz */
    HAL_DeInit();               /* reset all peripherals */

    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;
    for (uint32_t i = 0; i < 8u; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFu;    /* disable every interrupt */
        NVIC->ICPR[i] = 0xFFFFFFFFu;    /* and clear anything pending */
    }
    SCB->VTOR = vtor;
    __DSB();
    __ISB();
    __enable_irq();             /* the app expects interrupts on, like after reset */

    /* Set MSP and branch in one asm block: after MSP changes, the C compiler
     * must not touch the old stack frame again. */
    __asm volatile ("msr msp, %0\n\t"
                    "bx  %1\n\t"
                    : : "r" (sp), "r" (entry) : "memory");
    for (;;) { }
}
