/*
 * simlib.h - helpers shared by the PC test suite, the power-cut harness and
 * the simulated device: test keys, fake app images, provisioning, updating,
 * and "running" a simulated application.
 */
#ifndef SIMLIB_H
#define SIMLIB_H

#include <stdint.h>
#include "boot_core.h"
#include "updater.h"

/* TEST-ONLY keys derived from a fixed seed. Never used on hardware. */
typedef struct {
    uint8_t sk[64];
    uint8_t pk[32];
} sim_key_t;

void sim_key_from_seed(sim_key_t *k, uint8_t seed_byte);

/* Simulated app behaviour, stored in the fake body after the vector table. */
#define SIM_APP_MAGIC   0x50504153u   /* "SAPP" */
#define SIM_APP_GOOD    0u            /* self-test passes, confirms          */
#define SIM_APP_BUGGY   1u            /* hangs before confirming -> IWDG     */

/* Fake application body: [initial SP][reset vector][SAPP][behaviour][filler] */
void sim_make_body(uint8_t *buf, uint32_t size, uint32_t version, uint8_t slot, uint32_t behaviour);

/* Build a complete signed image exactly like tools/sign.py. Returns its size. */
uint32_t sim_make_image(uint8_t *out, uint32_t cap, const uint8_t *body, uint32_t body_len,
                        uint32_t version, uint8_t slot, const sim_key_t *key);

/* Convenience: body + image in one call (malloc'd, caller frees). */
uint8_t *sim_new_image(uint32_t *len_out, uint32_t body_len, uint32_t version, uint8_t slot,
                       uint32_t behaviour, const sim_key_t *key);

/* Factory programming of a slot (what STM32CubeProgrammer does). */
int sim_provision(uint8_t slot, const uint8_t *img, uint32_t len);

/* Send an image through the real updater in PROTO_CHUNK-sized pieces. */
int sim_do_update(const uint8_t *img, uint32_t len, upd_policy_t policy, uint8_t running_slot,
                  const uint8_t *public_key);

typedef enum { APP_RUNNING = 0, APP_HUNG } sim_app_result_t;

/* "Run" the application the bootloader chose: a good app confirms itself,
 * a buggy one hangs (and the watchdog will reset the chip). */
sim_app_result_t sim_run_app(const boot_decision_t *d, int *confirm_err);

void sim_hexdump_key(const char *name, const uint8_t *k, int n);

#endif
