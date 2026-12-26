/*
 * updater.h - receive a signed image into the INACTIVE slot (handoff 8.2).
 *
 *   updater_begin()  header arrives: early checks + signature, erase slot
 *   updater_write()  body chunks, strictly in order (re-sent chunks are OK)
 *   updater_finish() verify what is really in flash, then set metadata
 *                    (the metadata write is the very last step)
 *
 * All state lives in the caller's updater_t (no hidden static variables).
 */
#ifndef UPDATER_H
#define UPDATER_H

#include <stdint.h>
#include "sb_common.h"

typedef enum {
    /* From the running application: new image becomes PENDING and must pass
     * its trial boots. Version must be > active version and >= floor. */
    UPD_POLICY_UPDATE = 0,
    /* From bootloader recovery mode (no app running): image becomes ACTIVE
     * directly. Version must be >= floor (re-installing the same version is
     * allowed - it is not a downgrade). */
    UPD_POLICY_RECOVERY = 1
} upd_policy_t;

typedef enum { UPD_IDLE = 0, UPD_RECEIVING, UPD_DONE } upd_state_t;

typedef struct {
    upd_state_t  state;
    upd_policy_t policy;
    uint8_t      target_slot;
    uint32_t     body_size;
    uint32_t     written;     /* body bytes written so far */
    uint32_t     fw_version;
} updater_t;

/* Which slot an update would be written to right now. SB_OK or SB_ERR_*.
 * running_slot = slot of the running app, or SLOT_NONE in the bootloader. */
int updater_select_target(upd_policy_t policy, uint8_t running_slot, uint8_t *target);

/* hdr must hold at least the 0xA0 header bytes. */
int updater_begin(updater_t *u, upd_policy_t policy, uint8_t running_slot,
                  const uint8_t *hdr, uint32_t hdr_len, const uint8_t public_key[32]);

/* offset = byte offset inside the body. Every chunk except the last must be a
 * multiple of 4 bytes long. */
int updater_write(updater_t *u, uint32_t offset, const uint8_t *data, uint32_t len);

int updater_finish(updater_t *u, const uint8_t public_key[32]);

#endif
