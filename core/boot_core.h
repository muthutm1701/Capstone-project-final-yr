/*
 * boot_core.h - the bootloader decision logic (handoff Section 8.1).
 *
 * boot_run() decides WHAT to start and updates metadata; it does not jump.
 * The caller (STM32 bootloader main, or the PC simulator) then starts the
 * watchdog and jumps. Keeping the jump outside makes the logic testable.
 */
#ifndef BOOT_CORE_H
#define BOOT_CORE_H

#include <stdint.h>
#include "sb_common.h"

typedef struct {
    const uint8_t *public_key;   /* 32-byte Ed25519 public key */
} boot_config_t;

typedef enum {
    BOOT_ACT_JUMP = 0,           /* start the application at d->vtor       */
    BOOT_ACT_RECOVERY            /* nothing bootable: wait for an image     */
} boot_action_t;

typedef enum {
    BOOT_WHY_NONE = 0,
    BOOT_WHY_NORMAL,             /* active (confirmed) image                */
    BOOT_WHY_TRIAL,              /* pending image, trial boot n of 3        */
    BOOT_WHY_FACTORY,            /* first boot: metadata created            */
    BOOT_WHY_FALLBACK            /* active image bad, other slot used       */
} boot_why_t;

/* events: things that happened during this boot (bitmask) */
#define BOOT_EV_FACTORY     (1u << 0)
#define BOOT_EV_REJECT      (1u << 1)   /* pending image failed checks      */
#define BOOT_EV_ROLLBACK    (1u << 2)   /* pending image used all trials    */
#define BOOT_EV_FALLBACK    (1u << 3)
#define BOOT_EV_META_ERR    (1u << 4)   /* a metadata write failed          */
#define BOOT_EV_ACTIVE_BAD  (1u << 5)   /* active image failed verification */

typedef struct {
    boot_action_t action;
    boot_why_t    why;
    uint8_t       slot;          /* slot to start (SLOT_NONE for recovery)  */
    uint8_t       trial;         /* trial number for BOOT_WHY_TRIAL         */
    uint32_t      vtor;          /* vector table address of the app         */
    uint32_t      fw_version;
    uint32_t      events;
    int           reject_err;    /* why the pending image was rejected      */
    int           active_err;    /* why the active image failed             */
    uint32_t      sig_us;        /* verification timing of the chosen image */
    uint32_t      hash_us;
    uint32_t      verify_us;
    uint32_t      reset_reason;  /* PORT_RESET_* mask                       */
} boot_decision_t;

void boot_run(const boot_config_t *cfg, boot_decision_t *d);

const char *boot_why_str(boot_why_t why);

#endif
