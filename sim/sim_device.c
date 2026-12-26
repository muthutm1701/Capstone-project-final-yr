/*
 * sim_device.c - a simulated board on stdin/stdout, so the host tools can be
 * tested without hardware. stdin/stdout play the role of USART2: text log
 * lines and binary protocol frames share the stream, exactly like on the
 * NUCLEO's ST-LINK virtual COM port.
 *
 *   sim_device --flash flash.bin [--pubkey public.key]      run (boot loop)
 *   sim_device --flash flash.bin --provision image.img      factory-program
 *   sim_device --flash flash.bin --erase-all                blank chip
 *
 * The flash file is written through on every flash operation, so killing
 * this process at any instant behaves like pulling the power. Starting it
 * again is a power-on reset. EOF on stdin = power off.
 *
 * Optional realism: --erase-us-per-kb N --write-us N add flash delays
 * (placeholders until the real numbers are measured on the board).
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "boot_core.h"
#include "image.h"
#include "meta.h"
#include "proto.h"
#include "proto_dev.h"
#include "port_sim.h"
#include "simlib.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static uint8_t g_pubkey[32];

static void send_frame(const proto_frame_t *f)
{
    uint8_t wire[PROTO_MAX_FRAME];
    uint32_t n = proto_encode(f, wire, sizeof wire);
    fwrite(wire, 1, n, stdout);
    fflush(stdout);
}

/* Serve protocol requests until a reset is requested (1) or stdin closes (0). */
static int serve(upd_policy_t policy, uint8_t running_slot)
{
    proto_dev_t dev;
    proto_parser_t parser;
    proto_frame_t reply;
    int c;

    proto_dev_init(&dev, policy, running_slot, g_pubkey);
    proto_parser_init(&parser);
    while ((c = getchar()) != EOF) {
        if (proto_parser_feed(&parser, (uint8_t)c) != 1)
            continue;
        int action = proto_dev_handle(&dev, &parser.f, &reply);
        send_frame(&reply);
        if (action == PROTO_DEV_RESET) {
            port_log("UPDATE done, resetting\n");
            return 1;
        }
    }
    return 0;
}

static uint8_t *read_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}

static int provision(const char *img_path)
{
    uint32_t len;
    uint8_t *img = read_file(img_path, &len);
    uint8_t slot;
    int rc;

    if (!img || len < sizeof(image_header_t) || len > SB_SLOT_SIZE) {
        fprintf(stderr, "cannot read image %s\n", img_path);
        return 2;
    }
    slot = get_le32(&img[12]) == SB_SLOT_B_BASE + IMAGE_HEADER_AREA ? SLOT_B : SLOT_A;
    rc = sim_provision(slot, img, len);
    fprintf(stderr, "provisioned %s into slot %c: %s\n", img_path, slot_name(slot), rc ? "FAILED" : "ok");
    free(img);
    return rc ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *flash = NULL, *pub = NULL, *prov = NULL;
    uint32_t erase_us_kb = 0, write_us = 0;
    int erase_all = 0;
    boot_config_t cfg;
    sim_key_t k;

    for (int i = 1; i < argc; i++) {
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(argv[i], "--erase-all")) erase_all = 1;
        else if (!strcmp(argv[i], "--flash") && v) flash = argv[++i];
        else if (!strcmp(argv[i], "--pubkey") && v) pub = argv[++i];
        else if (!strcmp(argv[i], "--provision") && v) prov = argv[++i];
        else if (!strcmp(argv[i], "--erase-us-per-kb") && v) erase_us_kb = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--write-us") && v) write_us = (uint32_t)strtoul(argv[++i], NULL, 0);
        else {
            fprintf(stderr, "usage: sim_device --flash FILE [--pubkey KEY] [--provision IMG | --erase-all]\n"
                            "                  [--erase-us-per-kb N] [--write-us N]\n");
            return 2;
        }
    }
    if (!flash || sim_flash_attach(flash) != 0) {
        fprintf(stderr, "need a writable --flash file\n");
        return 2;
    }
    if (erase_all) {
        sim_flash_reset();
        return 0;
    }
    if (prov)
        return provision(prov);

    if (pub) {
        uint32_t n;
        uint8_t *key = read_file(pub, &n);
        if (!key || n != 32) {
            fprintf(stderr, "public key must be 32 raw bytes\n");
            return 2;
        }
        memcpy(g_pubkey, key, 32);
        free(key);
    } else {
        sim_key_from_seed(&k, 0x42);          /* TEST key */
        memcpy(g_pubkey, k.pk, 32);
    }
    cfg.public_key = g_pubkey;

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    sim_log_enable(1);
    sim_set_flash_delays(erase_us_kb, write_us);
    sim_set_reset_reason(PORT_RESET_POWER_ON);

    for (;;) {                                /* one iteration = one boot */
        boot_decision_t d;
        sim_app_result_t r;
        int cerr = SB_OK;

        port_log("SB bootloader (sim)\n");
        boot_run(&cfg, &d);
        if (d.action != BOOT_ACT_JUMP) {
            port_log("RECOVERY waiting for image\n");
            if (!serve(UPD_POLICY_RECOVERY, SLOT_NONE))
                return 0;
            sim_set_reset_reason(PORT_RESET_SOFTWARE);
            continue;
        }

        port_log("APP slot=%c v=%" PRIu32 " why=%s try=%u reset=%s\n", slot_name(d.slot), d.fw_version,
                 boot_why_str(d.why), (unsigned)d.trial, sb_reset_reason_str(d.reset_reason));
        r = sim_run_app(&d, &cerr);
        if (r == APP_HUNG) {
            port_log("SELFTEST FAIL (buggy build): hanging without feeding the watchdog\n");
            sim_set_reset_reason(PORT_RESET_IWDG);
            continue;                         /* the IWDG resets the chip */
        }
        port_log("CONFIRM %s slot=%c v=%" PRIu32 "\n", cerr == SB_OK ? "ok" : sb_err_str(cerr),
                 slot_name(d.slot), d.fw_version);
        if (!serve(UPD_POLICY_UPDATE, d.slot))
            return 0;
        sim_set_reset_reason(PORT_RESET_SOFTWARE);
    }
}
