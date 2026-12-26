/*
 * proto_dev.h - device side of the update protocol: turns request frames
 * into updater calls and builds the reply frame. Used by the STM32 app's
 * update task, the bootloader's recovery mode and the PC sim device.
 */
#ifndef PROTO_DEV_H
#define PROTO_DEV_H

#include <stdint.h>
#include "proto.h"
#include "updater.h"

typedef struct {
    updater_t      upd;
    upd_policy_t   policy;        /* UPDATE in the app, RECOVERY in bootloader */
    uint8_t        running_slot;  /* SLOT_NONE in the bootloader               */
    const uint8_t *public_key;
} proto_dev_t;

/* INFO reply payload layout (all little-endian) */
#define INFO_LEN 20u
/* [0] proto version  [1] running slot  [2] target slot (0xFF = none, see [7])
 * [3] active slot    [4] pending slot  [5] trial count  [6] policy
 * [7] target error (sb_err_t)  [8..11] active_version  [12..15] min_version
 * [16..19] fw_version of the running image (0 in the bootloader) */

#define PROTO_DEV_RESET 1   /* return value: caller must reset after replying */

void proto_dev_init(proto_dev_t *d, upd_policy_t policy, uint8_t running_slot,
                    const uint8_t *public_key);

/* Handle one request; fills *rs (always a reply). Returns 0 or PROTO_DEV_RESET. */
int proto_dev_handle(proto_dev_t *d, const proto_frame_t *rq, proto_frame_t *rs);

#endif
