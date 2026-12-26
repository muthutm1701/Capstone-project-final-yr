/*
 * Bootloader main (handoff Phase 4). Runs from 0x0800_0000 after every reset.
 *
 *   1. clocks, LED, UART, DWT timer, reset reason
 *   2. B1 held at reset -> recovery mode (manual escape hatch)
 *   3. boot_run(): decide what to start, update metadata (core/boot_core.c)
 *   4. start the IWDG, jump to the app
 *   5. nothing bootable -> recovery mode: wait for an image over UART
 */
#include <inttypes.h>
#include "stm32f4xx_hal.h"
#include "board.h"
#include "boot_core.h"
#include "handoff.h"
#include "port.h"
#include "port_stm32.h"
#include "proto.h"
#include "proto_dev.h"
#include "public_key.h"

void SysTick_Handler(void)
{
    HAL_IncTick();
}

static void send_frame(const proto_frame_t *f)
{
    uint8_t wire[PROTO_MAX_FRAME];
    uint32_t n = proto_encode(f, wire, sizeof wire);
    board_uart_write(wire, n);
}

/* Wait for a signed image over UART (same protocol as the app's updater,
 * but the image is installed as ACTIVE directly; see updater.h). */
static void __attribute__((noreturn)) recovery_mode(void)
{
    static proto_parser_t parser;
    static proto_frame_t reply;
    static proto_dev_t dev;
    uint32_t last_blink = HAL_GetTick();
    uint8_t b;

    proto_dev_init(&dev, UPD_POLICY_RECOVERY, SLOT_NONE, BOOT_PUBLIC_KEY);
    proto_parser_init(&parser);
    port_log("RECOVERY waiting for image on USART2 (%u baud)\n", (unsigned)BOARD_UART_BAUD);

    for (;;) {
        port_wdg_feed();       /* only matters if the IWDG was already started */
        if (HAL_GetTick() - last_blink >= 100u) {
            board_led_toggle();
            last_blink = HAL_GetTick();
        }
        while (board_uart_getc(&b)) {
            if (proto_parser_feed(&parser, b) != 1)
                continue;
            if (proto_dev_handle(&dev, &parser.f, &reply) == PROTO_DEV_RESET) {
                send_frame(&reply);
                port_log("RECOVERY image installed, resetting\n");
                port_reset();
            }
            send_frame(&reply);
        }
    }
}

int main(void)
{
    static const boot_config_t cfg = { BOOT_PUBLIC_KEY };
    boot_decision_t d;

    HAL_Init();
    board_clock_init();
    board_gpio_init();
    board_uart_init(BOARD_UART_BAUD);
    port_stm32_init();
    board_led_set(1);

    port_log("\nSB bootloader clk=%" PRIu32 "MHz\n", SystemCoreClock / 1000000u);

    if (board_button_pressed()) {
        port_log("RECOVERY forced (B1 held at reset)\n");
        recovery_mode();
    }

    boot_run(&cfg, &d);        /* prints the one-line BOOT report (R7) */

    if (d.action == BOOT_ACT_JUMP) {
        BOOT_HANDOFF->why = (uint8_t)d.why;
        BOOT_HANDOFF->trial = d.trial;
        BOOT_HANDOFF->slot = d.slot;
        BOOT_HANDOFF->reserved = 0;
        BOOT_HANDOFF->reset_reason = d.reset_reason;
        BOOT_HANDOFF->verify_us = d.verify_us;
        BOOT_HANDOFF->magic = BOOT_HANDOFF_MAGIC;
        board_led_set(0);
        port_wdg_start();      /* R6: watchdog runs whenever an app runs */
        port_jump(d.vtor);     /* returns only if the vector table is invalid */
        port_log("JUMP failed: bad vector table at 0x%08" PRIX32 "\n", d.vtor);
    }
    recovery_mode();
}
