/*
 * tests.c - PC test suite (handoff 1.6): unit tests, the ten system tests
 * T1..T10 from the handoff table, and extra edge cases found while building.
 *
 *   make test        (exit code 0 only if everything passes)
 *   build/tests -v   (also print the bootloader's log lines)
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "boot_core.h"
#include "crc32.h"
#include "image.h"
#include "meta.h"
#include "proto.h"
#include "proto_dev.h"
#include "updater.h"
#include "verify.h"
#include "port_sim.h"
#include "simlib.h"

#define BODY_LEN (8u * 1024u + 6u)   /* deliberately not a multiple of 4 */

static int g_fail;
#define CHECK(c) do { if (!(c)) { \
    printf("      CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); if (_a != _b) { \
    printf("      CHECK failed %s:%d: %s == %s (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); \
    g_fail = 1; } } while (0)

static sim_key_t     K;          /* trusted (test) signing key */
static sim_key_t     ATTACKER;   /* a different key            */
static boot_config_t CFG;

/* ---- helpers ------------------------------------------------------------- */

static uint8_t *img_new(uint32_t *len, uint32_t version, uint8_t slot, uint32_t behaviour)
{
    return sim_new_image(len, BODY_LEN, version, slot, behaviour, &K);
}

static void boot(boot_decision_t *d) { boot_run(&CFG, d); }

/* Corrupt one byte in flash by inverting all its bits (always a change). */
static void flip_byte(uint32_t addr)
{
    uint8_t x = (uint8_t)~port_flash_ptr(addr)[0];
    sim_flash_poke(addr, &x, 1);
}

static void boot_and_run(boot_decision_t *d)
{
    boot(d);
    if (d->action == BOOT_ACT_JUMP)
        sim_run_app(d, NULL);
}

static boot_meta_t meta_now(void)
{
    boot_meta_t m;
    memset(&m, 0, sizeof m);
    if (meta_read(&m) != SB_OK)
        m.magic = 0;
    return m;
}

/* Factory state: slot A holds v1, booted once and running. */
static void setup_v1(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 1, SLOT_A, SIM_APP_GOOD);
    boot_decision_t d;

    sim_flash_reset();
    sim_set_reset_reason(PORT_RESET_POWER_ON);
    sim_provision(SLOT_A, img, len);
    free(img);
    boot_and_run(&d);
}

/* State after a completed update: B holds confirmed v2, A still holds v1. */
static void setup_v2_confirmed(void)
{
    uint32_t len;
    uint8_t *img;
    boot_decision_t d;

    setup_v1();
    img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_A, K.pk);
    free(img);
    sim_set_reset_reason(PORT_RESET_SOFTWARE);
    boot_and_run(&d);    /* trial + confirm */
    boot(&d);            /* normal boot of B v2 */
}

static void force_pending(uint8_t slot)
{
    boot_meta_t m = meta_now();
    m.pending_slot = slot;
    m.trial_count = 0;
    meta_write(&m);
}

static void expect_boot(const boot_decision_t *d, boot_why_t why, uint8_t slot, uint32_t v)
{
    CHECK_EQ(d->action, BOOT_ACT_JUMP);
    CHECK_EQ(d->why, why);
    CHECK_EQ(d->slot, slot);
    CHECK_EQ(d->fw_version, v);
    CHECK_EQ(d->vtor, slot_base(slot) + IMAGE_HEADER_AREA);
}

/* ---- unit tests ---------------------------------------------------------- */

static void u1_flash(void)
{
    uint8_t buf[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    sim_flash_reset();
    CHECK_EQ(port_flash_erase_sector(SB_SLOT_A_SECTOR), 0);
    CHECK_EQ(port_flash_ptr(SB_SLOT_A_BASE)[100], 0xFF);
    CHECK_EQ(port_flash_write(SB_SLOT_A_BASE, buf, 8), 0);
    CHECK(memcmp(port_flash_ptr(SB_SLOT_A_BASE), buf, 8) == 0);
    CHECK_EQ(port_flash_write(SB_SLOT_A_BASE, buf, 8), -1);      /* not erased */
    CHECK_EQ(port_flash_write(SB_SLOT_A_BASE + 10, buf, 4), -1); /* unaligned  */
    CHECK_EQ(port_flash_write(SB_SLOT_A_BASE + 16, buf, 6), -1); /* odd length */
    CHECK_EQ(port_flash_erase_sector(SB_SLOT_A_SECTOR), 0);
    CHECK_EQ(port_flash_write(SB_SLOT_A_BASE, buf, 8), 0);       /* erased again */
    CHECK_EQ(port_flash_erase_sector(8), -1);
    CHECK_EQ(sim_sector_of(0x0801FFFFu), 4);
    CHECK_EQ(sim_sector_of(0x08020000u), 5);
}

static void u2_crc32(void)
{
    CHECK(crc32_compute("123456789", 9) == 0xCBF43926u);
    CHECK(crc32_compute("", 0) == 0x00000000u);
}

static void u3_proto(void)
{
    proto_frame_t f, *g;
    proto_parser_t p;
    uint8_t wire[PROTO_MAX_FRAME + 32];
    const char *noise = "BOOT slot=A v=1\r\n";
    uint32_t n, i;
    int got = 0;

    CHECK(crc16_ccitt((const uint8_t *)"123456789", 9, 0xFFFFu) == 0x29B1u);

    memset(&f, 0, sizeof f);
    f.type = PROTO_T_DATA;
    f.seq = 0x1234;
    f.len = PROTO_MAX_PAYLOAD;
    for (i = 0; i < f.len; i++)
        f.payload[i] = (uint8_t)(i * 7u);
    memcpy(wire, noise, strlen(noise));                 /* text before frame */
    n = proto_encode(&f, wire + strlen(noise), sizeof wire - strlen(noise));
    CHECK_EQ(n, PROTO_MAX_PAYLOAD + PROTO_OVERHEAD);
    n += (uint32_t)strlen(noise);

    proto_parser_init(&p);
    for (i = 0; i < n; i++)
        if (proto_parser_feed(&p, wire[i]) == 1)
            got++;
    g = &p.f;
    CHECK_EQ(got, 1);
    CHECK_EQ(g->type, PROTO_T_DATA);
    CHECK_EQ(g->seq, 0x1234);
    CHECK(g->len == f.len && memcmp(g->payload, f.payload, f.len) == 0);

    wire[strlen(noise) + 20] ^= 0x01;                   /* corrupt one byte  */
    proto_parser_init(&p);
    got = 0;
    for (i = 0; i < n; i++)
        got += proto_parser_feed(&p, wire[i]);
    CHECK_EQ(got, -1);

    f.len = PROTO_MAX_PAYLOAD + 1;                      /* too long to encode */
    CHECK_EQ(proto_encode(&f, wire, sizeof wire), 0);
}

static void u4_meta(void)
{
    boot_meta_t m, a, b;
    sim_flash_reset();
    CHECK_EQ(meta_read(&m), SB_ERR_NO_META);

    meta_init(&m);
    m.active_slot = SLOT_A; m.active_version = 1; m.min_version = 1;
    CHECK_EQ(meta_write(&m), SB_OK);
    CHECK_EQ(meta_read(&m), SB_OK);
    CHECK_EQ(m.seq, 1);
    CHECK_EQ(meta_read_copy(0, &a), SB_OK);           /* first write -> copy A */
    CHECK_EQ(meta_read_copy(1, &b), SB_ERR_NO_META);

    m.active_version = 2;
    CHECK_EQ(meta_write(&m), SB_OK);                   /* second -> copy B */
    CHECK_EQ(meta_read_copy(1, &b), SB_OK);
    CHECK_EQ(b.seq, 2);
    m.active_version = 3;
    CHECK_EQ(meta_write(&m), SB_OK);                   /* third -> copy A again */
    CHECK_EQ(meta_read_copy(0, &a), SB_OK);
    CHECK_EQ(a.seq, 3);

    /* corrupt the newest copy (A, seq 3): reader falls back to B (seq 2) */
    flip_byte(SB_META_A_ADDR + 12);
    CHECK_EQ(meta_read(&m), SB_OK);
    CHECK_EQ(m.seq, 2);
    CHECK_EQ(m.active_version, 2);
    /* next write repairs the invalid copy and continues the sequence */
    CHECK_EQ(meta_write(&m), SB_OK);
    CHECK_EQ(meta_read_copy(0, &a), SB_OK);
    CHECK_EQ(a.seq, 3);
}

static void u5_verify(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 7, SLOT_B, SIM_APP_GOOD);
    verify_info_t vi;
    uint8_t x;

    sim_flash_reset();
    sim_provision(SLOT_B, img, len);
    CHECK_EQ(verify_image(SLOT_B, K.pk, &vi), SB_OK);
    CHECK_EQ(vi.fw_version, 7);
    CHECK_EQ(verify_image(SLOT_B, ATTACKER.pk, NULL), SB_ERR_SIGNATURE);
    CHECK_EQ(verify_image(SLOT_A, K.pk, NULL), SB_ERR_MAGIC);       /* empty slot */

    x = port_flash_ptr(SB_SLOT_B_BASE + IMAGE_HEADER_AREA + 100)[0] ^ 0x80;
    sim_flash_poke(SB_SLOT_B_BASE + IMAGE_HEADER_AREA + 100, &x, 1);
    CHECK_EQ(verify_image(SLOT_B, K.pk, NULL), SB_ERR_HASH);

    sim_provision(SLOT_B, img, len);
    x = port_flash_ptr(SB_SLOT_B_BASE + 0x30)[0] ^ 0x01;            /* inside body_sha512 */
    sim_flash_poke(SB_SLOT_B_BASE + 0x30, &x, 1);
    CHECK_EQ(verify_image(SLOT_B, K.pk, NULL), SB_ERR_SIGNATURE);

    sim_provision(SLOT_B, img, len);
    x = 0xEE;                                                       /* padding is not signed */
    sim_flash_poke(SB_SLOT_B_BASE + 0x1F0, &x, 1);
    CHECK_EQ(verify_image(SLOT_B, K.pk, NULL), SB_OK);
    free(img);
}

static void u6_updater_chunks(void)
{
    uint32_t len;
    uint8_t *img;
    updater_t u;
    const uint8_t *body;

    setup_v1();
    img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    body = img + IMAGE_HEADER_AREA;
    CHECK_EQ(updater_begin(&u, UPD_POLICY_UPDATE, SLOT_A, img, sizeof(image_header_t), K.pk), SB_OK);
    CHECK_EQ(u.target_slot, SLOT_B);
    CHECK_EQ(updater_write(&u, 0, body, 256), SB_OK);
    CHECK_EQ(updater_write(&u, 0, body, 256), SB_OK);                /* resend: OK  */
    CHECK_EQ(updater_write(&u, 512, body + 512, 256), SB_ERR_STATE); /* gap         */
    CHECK_EQ(updater_write(&u, 256, body + 256, 7), SB_ERR_ARG);     /* ragged mid  */
    CHECK_EQ(updater_finish(&u, K.pk), SB_ERR_STATE);                /* incomplete  */
    for (uint32_t off = 256; off < BODY_LEN; off += 256) {
        uint32_t n = BODY_LEN - off < 256 ? BODY_LEN - off : 256;
        CHECK_EQ(updater_write(&u, off, body + off, n), SB_OK);
    }
    CHECK_EQ(updater_write(&u, BODY_LEN - 2, body, 4), SB_ERR_SIZE); /* past end    */
    CHECK_EQ(updater_finish(&u, K.pk), SB_OK);
    CHECK_EQ(meta_now().pending_slot, SLOT_B);
    free(img);
}

static void u7_powercut_primitive(void)
{
    jmp_buf env;
    uint32_t words[4] = { 0, 0x12345678u, 0, 0 };
    volatile int cut = 0;

    sim_flash_reset();
    port_flash_erase_sector(SB_SLOT_A_SECTOR);
    sim_ops_reset();
    if (setjmp(env) == 0) {
        sim_cut_arm(2, &env);               /* tear the 2nd word of this write */
        port_flash_write(SB_SLOT_A_BASE, words, sizeof words);
    } else {
        cut = 1;
    }
    sim_cut_disarm();
    CHECK_EQ(cut, 1);
    CHECK_EQ(sim_cut_info()->type, SIM_OP_WRITE);
    CHECK(sim_cut_info()->addr == SB_SLOT_A_BASE + 4);
    CHECK_EQ(get_le32(port_flash_ptr(SB_SLOT_A_BASE)), 0);           /* word 1 done   */
    CHECK((get_le32(port_flash_ptr(SB_SLOT_A_BASE + 4)) & 0x12345678u) == 0x12345678u); /* only 1->0 partial */
    CHECK_EQ(get_le32(port_flash_ptr(SB_SLOT_A_BASE + 8)), (long)0xFFFFFFFFu); /* never written */
}

/* ---- system tests T1..T10 ------------------------------------------------ */

static void t1_factory(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 1, SLOT_A, SIM_APP_GOOD);
    boot_decision_t d;
    boot_meta_t m;

    sim_flash_reset();
    sim_provision(SLOT_A, img, len);
    free(img);
    boot(&d);
    expect_boot(&d, BOOT_WHY_FACTORY, SLOT_A, 1);
    CHECK(d.events & BOOT_EV_FACTORY);
    m = meta_now();
    CHECK_EQ(m.magic, (long)META_MAGIC);
    CHECK_EQ(m.active_slot, SLOT_A);
    CHECK_EQ(m.min_version, 1);
    CHECK_EQ(m.pending_slot, SLOT_NONE);
    boot(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_A, 1);
}

static void t2_update(void)
{
    uint32_t len;
    uint8_t *img;
    boot_decision_t d;
    boot_meta_t m;
    int cerr;

    setup_v1();
    img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_A, K.pk), SB_OK);
    free(img);
    m = meta_now();
    CHECK_EQ(m.pending_slot, SLOT_B);
    CHECK_EQ(m.active_slot, SLOT_A);
    CHECK_EQ(m.min_version, 1);                    /* floor not raised yet */

    sim_set_reset_reason(PORT_RESET_SOFTWARE);
    boot(&d);
    expect_boot(&d, BOOT_WHY_TRIAL, SLOT_B, 2);
    CHECK_EQ(d.trial, 1);
    CHECK_EQ(meta_now().trial_count, 1);
    CHECK_EQ(sim_run_app(&d, &cerr), APP_RUNNING);
    CHECK_EQ(cerr, SB_OK);
    m = meta_now();
    CHECK_EQ(m.active_slot, SLOT_B);
    CHECK_EQ(m.active_version, 2);
    CHECK_EQ(m.min_version, 2);
    CHECK_EQ(m.pending_slot, SLOT_NONE);
    boot(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);
}

/* Both attack paths for a bad v2 image meant for slot B:
 *  (a) through the updater  -> refused before the metadata changes
 *  (b) written straight into flash + pending forced (attacker bypassing the
 *      updater) -> the bootloader itself rejects it and boots A v1 */
static void attack_both_ways(uint8_t *img, uint32_t len, int expect_upd, int expect_boot_err)
{
    boot_decision_t d;

    setup_v1();
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_A, K.pk), expect_upd);
    CHECK_EQ(meta_now().pending_slot, SLOT_NONE);
    boot(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_A, 1);

    setup_v1();
    sim_provision(SLOT_B, img, len);
    force_pending(SLOT_B);
    boot(&d);
    CHECK(d.events & BOOT_EV_REJECT);
    CHECK_EQ(d.reject_err, expect_boot_err);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_A, 1);
    CHECK_EQ(meta_now().pending_slot, SLOT_NONE);
}

static void t3_tampered_body(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    img[IMAGE_HEADER_AREA + 1000] ^= 0x01;
    attack_both_ways(img, len, SB_ERR_HASH, SB_ERR_HASH);
    free(img);
}

static void t4_tampered_version(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    put_le32(&img[8], 0x102);     /* attacker bumps fw_version in the header */
    attack_both_ways(img, len, SB_ERR_SIGNATURE, SB_ERR_SIGNATURE);
    free(img);
}

static void t5_wrong_key(void)
{
    uint32_t len;
    uint8_t *img = sim_new_image(&len, BODY_LEN, 2, SLOT_B, SIM_APP_GOOD, &ATTACKER);
    attack_both_ways(img, len, SB_ERR_SIGNATURE, SB_ERR_SIGNATURE);
    free(img);
}

static void t6_downgrade(void)
{
    uint32_t len;
    uint8_t *v1 = img_new(&len, 1, SLOT_A, SIM_APP_GOOD);
    uint8_t *v2 = img_new(&len, 2, SLOT_A, SIM_APP_GOOD);
    boot_decision_t d;

    setup_v2_confirmed();                     /* active B v2, floor 2 */
    CHECK_EQ(sim_do_update(v1, len, UPD_POLICY_UPDATE, SLOT_B, K.pk), SB_ERR_ROLLBACK);
    CHECK_EQ(sim_do_update(v2, len, UPD_POLICY_UPDATE, SLOT_B, K.pk), SB_ERR_ROLLBACK); /* not newer */

    sim_provision(SLOT_A, v1, len);           /* genuine but old image */
    force_pending(SLOT_A);
    boot(&d);
    CHECK(d.events & BOOT_EV_REJECT);
    CHECK_EQ(d.reject_err, SB_ERR_ROLLBACK);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);
    free(v1);
    free(v2);
}

static void t7_wrong_slot(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 3, SLOT_B, SIM_APP_GOOD);   /* linked for B */
    boot_decision_t d;

    setup_v2_confirmed();                      /* inactive slot is A */
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_B, K.pk), SB_ERR_LOAD_ADDR);

    sim_provision(SLOT_A, img, len);
    force_pending(SLOT_A);
    boot(&d);
    CHECK(d.events & BOOT_EV_REJECT);
    CHECK_EQ(d.reject_err, SB_ERR_LOAD_ADDR);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);
    free(img);
}

static void t8_buggy_rollback(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 3, SLOT_A, SIM_APP_BUGGY);
    boot_decision_t d;
    boot_meta_t m;

    setup_v2_confirmed();
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_B, K.pk), SB_OK);
    free(img);
    sim_set_reset_reason(PORT_RESET_SOFTWARE);
    for (uint8_t t = 1; t <= SB_MAX_TRIALS; t++) {
        boot(&d);
        expect_boot(&d, BOOT_WHY_TRIAL, SLOT_A, 3);
        CHECK_EQ(d.trial, t);
        CHECK_EQ(sim_run_app(&d, NULL), APP_HUNG);
        sim_set_reset_reason(PORT_RESET_IWDG);      /* watchdog bites */
    }
    boot(&d);
    CHECK(d.events & BOOT_EV_ROLLBACK);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);
    m = meta_now();
    CHECK_EQ(m.pending_slot, SLOT_NONE);
    CHECK_EQ(m.min_version, 2);                     /* floor never rose to 3 */
    CHECK(m.flags & META_FLAG_BAD_A);

    /* a later good update to the same slot works and clears the bad mark */
    img = img_new(&len, 4, SLOT_A, SIM_APP_GOOD);
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_B, K.pk), SB_OK);
    free(img);
    boot_and_run(&d);
    expect_boot(&d, BOOT_WHY_TRIAL, SLOT_A, 4);
    m = meta_now();
    CHECK_EQ(m.active_slot, SLOT_A);
    CHECK_EQ(m.min_version, 4);
    CHECK(!(m.flags & META_FLAG_BAD_A));
}

static void corrupt_body(uint8_t slot)
{
    uint32_t a = slot_base(slot) + IMAGE_HEADER_AREA + 64;
    uint8_t x = port_flash_ptr(a)[0] ^ 0x10;    /* a single bit flip */
    sim_flash_poke(a, &x, 1);
}

static void t9_active_corrupted(void)
{
    uint32_t len;
    uint8_t *img;
    boot_decision_t d;
    boot_meta_t m;

    /* (a) other slot allowed by the floor -> fall back to it */
    img = img_new(&len, 1, SLOT_A, SIM_APP_GOOD);
    sim_flash_reset();
    sim_provision(SLOT_A, img, len);
    free(img);
    img = img_new(&len, 1, SLOT_B, SIM_APP_GOOD);
    sim_provision(SLOT_B, img, len);
    free(img);
    boot(&d);
    expect_boot(&d, BOOT_WHY_FACTORY, SLOT_A, 1);
    corrupt_body(SLOT_A);
    boot(&d);
    CHECK(d.events & BOOT_EV_ACTIVE_BAD);
    CHECK_EQ(d.active_err, SB_ERR_HASH);
    expect_boot(&d, BOOT_WHY_FALLBACK, SLOT_B, 1);
    CHECK_EQ(meta_now().active_slot, SLOT_B);

    /* (b) other slot below the floor -> recovery mode (security > availability) */
    setup_v2_confirmed();
    corrupt_body(SLOT_B);
    boot(&d);
    CHECK_EQ(d.action, BOOT_ACT_RECOVERY);
    CHECK_EQ(d.slot, SLOT_NONE);

    /* (c) recovery install over UART: same version is allowed (not a
     *     downgrade), older is not; it becomes active directly */
    img = img_new(&len, 1, SLOT_A, SIM_APP_GOOD);
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_RECOVERY, SLOT_NONE, K.pk), SB_ERR_ROLLBACK);
    free(img);
    img = img_new(&len, 2, SLOT_A, SIM_APP_GOOD);
    CHECK_EQ(sim_do_update(img, len, UPD_POLICY_RECOVERY, SLOT_NONE, K.pk), SB_OK);
    free(img);
    boot_and_run(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_A, 2);
    m = meta_now();
    CHECK_EQ(m.active_slot, SLOT_A);
    CHECK_EQ(m.min_version, 2);
}

static void t10_meta_copy_corrupted(void)
{
    boot_meta_t a, b, m;
    boot_decision_t d;
    uint32_t newer, older;

    /* corrupt the OLDER copy: no visible effect */
    setup_v2_confirmed();
    meta_read_copy(0, &a);
    meta_read_copy(1, &b);
    newer = a.seq > b.seq ? SB_META_A_ADDR : SB_META_B_ADDR;
    older = a.seq > b.seq ? SB_META_B_ADDR : SB_META_A_ADDR;
    flip_byte(older + 12);
    boot(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);

    /* corrupt the NEWER copy: the older state (B pending, 1 trial used) is
     * used; B is trial-booted, confirms, and the state heals itself */
    setup_v2_confirmed();
    flip_byte(newer + 12);
    CHECK_EQ(meta_read(&m), SB_OK);
    CHECK_EQ(m.pending_slot, SLOT_B);
    boot_and_run(&d);
    expect_boot(&d, BOOT_WHY_TRIAL, SLOT_B, 2);
    m = meta_now();
    CHECK_EQ(m.active_slot, SLOT_B);
    CHECK_EQ(m.min_version, 2);

    /* both copies gone: factory path picks the highest valid version */
    setup_v2_confirmed();
    flip_byte(SB_META_A_ADDR + 12);
    flip_byte(SB_META_B_ADDR + 12);
    boot(&d);
    expect_boot(&d, BOOT_WHY_FACTORY, SLOT_B, 2);
    CHECK_EQ(meta_now().min_version, 2);
}

/* ---- extra tests ---------------------------------------------------------- */

static void x1_busy_during_trial(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    uint8_t *img3 = img_new(&len, 3, SLOT_A, SIM_APP_GOOD);
    boot_decision_t d;
    updater_t u;

    setup_v1();
    sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_A, K.pk);
    boot(&d);                                         /* B in trial, unconfirmed */
    expect_boot(&d, BOOT_WHY_TRIAL, SLOT_B, 2);
    CHECK_EQ(updater_begin(&u, UPD_POLICY_UPDATE, SLOT_B, img3, sizeof(image_header_t), K.pk),
             SB_ERR_BUSY);
    CHECK(verify_image(SLOT_A, K.pk, NULL) == SB_OK);  /* fallback untouched */
    free(img);
    free(img3);
}

static void x2_no_fallback_to_rolled_back(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 3, SLOT_A, SIM_APP_BUGGY);
    boot_decision_t d;

    setup_v2_confirmed();
    sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_B, K.pk);
    free(img);
    for (int i = 0; i < 4; i++)
        boot_and_run(&d);                             /* 3 trials + rollback */
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_B, 2);
    corrupt_body(SLOT_B);
    boot(&d);                                         /* A is buggy: do not use it */
    CHECK_EQ(d.action, BOOT_ACT_RECOVERY);
}

static void x3_bootloader_protected(void)
{
    uint32_t w = 0;
    CHECK_EQ(port_flash_erase_sector(0), -1);
    CHECK_EQ(port_flash_erase_sector(2), -1);
    CHECK_EQ(port_flash_write(SB_BOOT_BASE + 0x100, &w, 4), -1);
}

static void x4_powercut_during_update(void)
{
    uint32_t len;
    uint8_t *img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    jmp_buf env;
    boot_decision_t d;
    volatile int cut = 0;

    setup_v1();
    sim_ops_reset();
    if (setjmp(env) == 0) {
        sim_cut_arm(100, &env);
        sim_do_update(img, len, UPD_POLICY_UPDATE, SLOT_A, K.pk);
    } else {
        cut = 1;
    }
    sim_cut_disarm();
    CHECK_EQ(cut, 1);
    sim_set_reset_reason(PORT_RESET_POWER_ON);
    boot(&d);
    expect_boot(&d, BOOT_WHY_NORMAL, SLOT_A, 1);      /* old firmware keeps running */
    free(img);
}

static void x5_protocol_end_to_end(void)
{
    uint32_t len, off;
    uint8_t *img = img_new(&len, 2, SLOT_B, SIM_APP_GOOD);
    proto_dev_t dev;
    proto_frame_t rq, rs;
    boot_decision_t d;
    uint16_t seq = 0;

    setup_v1();
    proto_dev_init(&dev, UPD_POLICY_UPDATE, SLOT_A, K.pk);

    memset(&rq, 0, sizeof rq);
    rq.type = PROTO_T_INFO; rq.seq = seq++; rq.len = 0;
    CHECK_EQ(proto_dev_handle(&dev, &rq, &rs), 0);
    CHECK_EQ(rs.type, PROTO_T_ACK);
    CHECK_EQ(rs.len, INFO_LEN);
    CHECK_EQ(rs.payload[1], SLOT_A);                  /* running */
    CHECK_EQ(rs.payload[2], SLOT_B);                  /* target  */
    CHECK_EQ(get_le32(&rs.payload[16]), 1);

    rq.type = PROTO_T_START; rq.seq = seq++; rq.len = sizeof(image_header_t);
    memcpy(rq.payload, img, rq.len);
    proto_dev_handle(&dev, &rq, &rs);
    CHECK_EQ(rs.type, PROTO_T_ACK);
    CHECK_EQ(rs.payload[0], SLOT_B);

    for (off = 0; off < len - IMAGE_HEADER_AREA; off += PROTO_CHUNK) {
        uint32_t n = len - IMAGE_HEADER_AREA - off;
        if (n > PROTO_CHUNK) n = PROTO_CHUNK;
        rq.type = PROTO_T_DATA; rq.seq = seq++; rq.len = (uint16_t)(4u + n);
        put_le32(rq.payload, off);
        memcpy(&rq.payload[4], img + IMAGE_HEADER_AREA + off, n);
        proto_dev_handle(&dev, &rq, &rs);
        CHECK_EQ(rs.type, PROTO_T_ACK);
        CHECK_EQ(get_le32(rs.payload), off + n);
    }
    rq.type = PROTO_T_DATA; rq.seq = seq++; rq.len = 4u + 4u;   /* bogus offset */
    put_le32(rq.payload, 4);
    proto_dev_handle(&dev, &rq, &rs);
    CHECK_EQ(rs.type, PROTO_T_NACK);

    rq.type = PROTO_T_END; rq.seq = seq++; rq.len = 0;
    CHECK_EQ(proto_dev_handle(&dev, &rq, &rs), PROTO_DEV_RESET);
    CHECK_EQ(rs.type, PROTO_T_ACK);
    CHECK_EQ(get_le32(rs.payload), 2);
    boot(&d);
    expect_boot(&d, BOOT_WHY_TRIAL, SLOT_B, 2);
    free(img);
}

/* ---- runner -------------------------------------------------------------- */

typedef struct { const char *id, *name; void (*fn)(void); int group; } test_t;

static const test_t k_tests[] = {
    { "U1",  "fake flash: erase/write/read + strict rules",        u1_flash, 0 },
    { "U2",  "CRC-32 check value 0xCBF43926",                       u2_crc32, 0 },
    { "U3",  "CRC-16 + frame encode/parse, noise, corruption",      u3_proto, 0 },
    { "U4",  "metadata: seq, alternating copies, corrupt newest",   u4_meta, 0 },
    { "U5",  "verify: valid / wrong key / body / header / padding", u5_verify, 0 },
    { "U6",  "updater: resend, gap, ragged chunk, incomplete",      u6_updater_chunks, 0 },
    { "U7",  "power-cut injection tears exactly one word",          u7_powercut_primitive, 0 },
    { "T1",  "factory boot (only slot A v1)",                       t1_factory, 1 },
    { "T2",  "valid update v1 -> v2 (trial -> confirm)",            t2_update, 1 },
    { "T3",  "tampered body (1 byte) rejected",                     t3_tampered_body, 1 },
    { "T4",  "tampered header version rejected",                    t4_tampered_version, 1 },
    { "T5",  "image signed with wrong key rejected",                t5_wrong_key, 1 },
    { "T6",  "downgrade after v2 confirmed rejected",               t6_downgrade, 1 },
    { "T7",  "image built for the other slot rejected",             t7_wrong_slot, 1 },
    { "T8",  "buggy v3 never confirms -> rollback after 3 trials",  t8_buggy_rollback, 1 },
    { "T9",  "active image corrupted: fallback / recovery",         t9_active_corrupted, 1 },
    { "T10", "one metadata copy corrupted",                         t10_meta_copy_corrupted, 1 },
    { "X1",  "updater refuses while running an unconfirmed image",  x1_busy_during_trial, 2 },
    { "X2",  "rolled-back slot is never used as fallback",          x2_no_fallback_to_rolled_back, 2 },
    { "X3",  "bootloader sectors cannot be erased/written",         x3_bootloader_protected, 2 },
    { "X4",  "power cut mid-update: old firmware still boots",      x4_powercut_during_update, 2 },
    { "X5",  "UART protocol end to end (INFO/START/DATA/END)",      x5_protocol_end_to_end, 2 },
};

int main(int argc, char **argv)
{
    static const char *group_names[] = { "Unit tests", "System tests (T1-T10)", "Extra tests" };
    int pass[3] = { 0 }, total[3] = { 0 };
    int all_ok = 1;

    sim_log_enable(argc > 1 && strcmp(argv[1], "-v") == 0);
    sim_key_from_seed(&K, 0x42);
    sim_key_from_seed(&ATTACKER, 0x66);
    CFG.public_key = K.pk;

    for (size_t i = 0; i < sizeof k_tests / sizeof k_tests[0]; i++) {
        const test_t *t = &k_tests[i];
        g_fail = 0;
        sim_flash_reset();
        sim_set_reset_reason(PORT_RESET_POWER_ON);
        t->fn();
        printf("[%s] %-4s %s\n", g_fail ? "FAIL" : "PASS", t->id, t->name);
        total[t->group]++;
        if (!g_fail)
            pass[t->group]++;
        else
            all_ok = 0;
    }
    printf("\n");
    for (int g = 0; g < 3; g++)
        printf("%-22s %d/%d %s\n", group_names[g], pass[g], total[g],
               pass[g] == total[g] ? "PASS" : "FAIL");
    printf("%s\n", all_ok ? "ALL PASS" : "SOME TESTS FAILED");
    return all_ok ? 0 : 1;
}
