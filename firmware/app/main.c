/*
 * Demo application (handoff Phase 5). Built twice per version: once linked
 * for slot A (0x0802_0200), once for slot B (0x0804_0200).
 *
 * FreeRTOS tasks
 *   heartbeat  blink LD2; feed the IWDG only if every other task checked in
 *              since the last beat (watchdog-manager pattern)
 *   work       dummy processing loop: proves the device keeps working while
 *              an update downloads in the background
 *   update     UART frames -> updater -> inactive slot -> reset (S2)
 *   selftest   after 5 s of healthy running -> meta_confirm() (R5)
 *              BUGGY build: hangs instead, so the IWDG resets the chip and the
 *              bootloader eventually rolls back
 */
#include <inttypes.h>
#include <string.h>
#include "stm32f4xx_hal.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "board.h"
#include "boot_core.h"
#include "crc32.h"
#include "handoff.h"
#include "image.h"
#include "meta.h"
#include "port.h"
#include "port_stm32.h"
#include "proto.h"
#include "proto_dev.h"
#include "public_key.h"

#ifndef APP_SLOT
#error "build with -DAPP_SLOT=0 (slot A) or -DAPP_SLOT=1 (slot B)"
#endif
#ifndef APP_BUGGY
#define APP_BUGGY 0
#endif
#ifndef APP_PAD_KB
#define APP_PAD_KB 0
#endif

#define SELFTEST_MS     5000u
#define ALIVE_WORK      (1u << 0)
#define ALIVE_UPDATE    (1u << 1)
#define ALIVE_SELFTEST  (1u << 2)

#if APP_PAD_KB > 0
/* Inflates the image for the update-time vs image-size experiment (E6). */
static const uint8_t k_pad[APP_PAD_KB * 1024u] = { 0x5A };
#endif

static volatile uint32_t s_alive;
static volatile uint32_t s_required = ALIVE_WORK | ALIVE_UPDATE | ALIVE_SELFTEST;
static volatile uint32_t s_work_iter;
static volatile uint32_t s_missed_beats;
static SemaphoreHandle_t s_uart_mutex;

static void checkin(uint32_t bit) { __atomic_fetch_or(&s_alive, bit, __ATOMIC_RELAXED); }

/* ---- UART locking: log lines and protocol frames never interleave ------- */

void board_uart_lock(void)
{
    if (s_uart_mutex && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
        xSemaphoreTake(s_uart_mutex, portMAX_DELAY);
}

void board_uart_unlock(void)
{
    if (s_uart_mutex && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
        xSemaphoreGive(s_uart_mutex);
}

static void send_frame(const proto_frame_t *f)
{
    uint8_t wire[PROTO_MAX_FRAME];
    uint32_t n = proto_encode(f, wire, sizeof wire);
    board_uart_lock();
    board_uart_write(wire, n);
    board_uart_unlock();
}

/* ---- tasks --------------------------------------------------------------- */

static void heartbeat_task(void *arg)
{
    TickType_t t = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&t, pdMS_TO_TICKS(250));
        board_led_toggle();
        uint32_t seen = __atomic_exchange_n(&s_alive, 0u, __ATOMIC_RELAXED);
        if ((seen & s_required) == s_required)
            port_wdg_feed();
        else
            s_missed_beats++;
    }
}

static void work_task(void *arg)
{
    static uint8_t buf[256];
    for (;;) {
        buf[s_work_iter & 0xFFu] ^= (uint8_t)crc32_compute(buf, sizeof buf);
        s_work_iter++;
        checkin(ALIVE_WORK);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void update_task(void *arg)
{
    static proto_parser_t parser;
    static proto_frame_t reply;
    static proto_dev_t dev;
    uint8_t b;

    proto_dev_init(&dev, UPD_POLICY_UPDATE, APP_SLOT, BOOT_PUBLIC_KEY);
    proto_parser_init(&parser);
    for (;;) {
        while (board_uart_getc(&b)) {
            if (proto_parser_feed(&parser, b) != 1)
                continue;
            int action = proto_dev_handle(&dev, &parser.f, &reply);
            send_frame(&reply);
            if (action == PROTO_DEV_RESET) {
                port_log("UPDATE done, resetting (update stack free %" PRIu32 " words)\n",
                         (uint32_t)uxTaskGetStackHighWaterMark(NULL));
                vTaskDelay(pdMS_TO_TICKS(20));
                port_reset();
            }
        }
        checkin(ALIVE_UPDATE);
        vTaskDelay(1);
    }
}

static void selftest_task(void *arg)
{
    TickType_t start = xTaskGetTickCount();
    uint32_t work_before = s_work_iter;

    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(SELFTEST_MS)) {
        checkin(ALIVE_SELFTEST);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

#if APP_BUGGY
    (void)work_before;
    port_log("SELFTEST FAIL (buggy build): hanging without feeding the watchdog\n");
    taskDISABLE_INTERRUPTS();
    for (;;) { }
#else
    if (s_work_iter - work_before < 100u || s_missed_beats > 2u) {
        port_log("SELFTEST FAIL work=%" PRIu32 " missed=%" PRIu32 " - not confirming\n",
                 s_work_iter - work_before, s_missed_beats);
        s_required &= ~ALIVE_SELFTEST;
        vTaskDelete(NULL);
    }
    int err = meta_confirm(APP_SLOT);
    port_log("CONFIRM %s slot=%c v=%" PRIu32 "\n", err == SB_OK ? "ok" : sb_err_str(err),
             slot_name(APP_SLOT), image_header(APP_SLOT)->fw_version);
    s_required &= ~ALIVE_SELFTEST;   /* finished: heartbeat no longer waits for us */
    vTaskDelete(NULL);
#endif
}

/* ---- FreeRTOS hooks ------------------------------------------------------ */

extern void xPortSysTickHandler(void);

/* SysTick drives both the HAL millisecond tick and the FreeRTOS tick. */
void SysTick_Handler(void)
{
    HAL_IncTick();
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED)
        xPortSysTickHandler();
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    (void)name;
    board_fatal();
}

void vApplicationMallocFailedHook(void)
{
    board_fatal();
}

/* ---- main ---------------------------------------------------------------- */

int main(void)
{
    boot_handoff_t h;
    const char *why = "DIRECT";   /* started by a debugger, not the bootloader */

    memcpy(&h, (const void *)BOOT_HANDOFF, sizeof h);
    BOOT_HANDOFF->magic = 0;

    HAL_Init();
    board_clock_init();
    board_gpio_init();
    board_uart_init(BOARD_UART_BAUD);
    port_stm32_init();
    port_wdg_start();   /* already running if the bootloader started us; same settings */

    if (h.magic == BOOT_HANDOFF_MAGIC)
        why = boot_why_str((boot_why_t)h.why);
    port_log("APP slot=%c v=%" PRIu32 " why=%s try=%u reset=%s%s\n", slot_name(APP_SLOT),
             image_header(APP_SLOT)->fw_version, why, (unsigned)h.trial,
             sb_reset_reason_str(h.magic == BOOT_HANDOFF_MAGIC ? h.reset_reason : port_reset_reason()),
             APP_BUGGY ? " BUGGY" : "");
#if APP_PAD_KB > 0
    port_log("APP padding %u KB (check 0x%02x)\n", (unsigned)APP_PAD_KB,
             (unsigned)*(volatile const uint8_t *)&k_pad[0]);
#endif

    s_uart_mutex = xSemaphoreCreateMutex();
    if (!s_uart_mutex ||
        xTaskCreate(heartbeat_task, "heartbeat", 256, NULL, 1, NULL) != pdPASS ||
        xTaskCreate(work_task, "work", 256, NULL, 2, NULL) != pdPASS ||
        xTaskCreate(update_task, "update", 1536, NULL, 3, NULL) != pdPASS ||
        xTaskCreate(selftest_task, "selftest", 512, NULL, 2, NULL) != pdPASS)
        board_fatal();

    vTaskStartScheduler();
    board_fatal();      /* only reached if the scheduler could not start */
}
