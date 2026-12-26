/*
 * meta.h - power-loss-safe boot metadata (handoff Section 7.2).
 *
 * One 40-byte record per metadata sector (S3 = copy A, S4 = copy B).
 * Reading: the valid copy (magic + CRC + sane fields) with the highest seq wins.
 * Writing: overwrite the invalid or older copy only, so the other copy keeps
 * the previous valid state if power is lost mid-way.
 */
#ifndef META_H
#define META_H

#include <stdint.h>
#include "sb_common.h"

#define META_MAGIC 0x4154454Du   /* "META" */

/* flags: a slot whose image was rolled back (failed its trial boots) is marked
 * bad, so it is never used as a fallback until the updater rewrites it.
 * (Uses the byte the handoff called reserved0.) */
#define META_FLAG_BAD_A  (1u << 0)
#define META_FLAG_BAD_B  (1u << 1)
#define META_FLAG_BAD(slot) ((uint8_t)((slot) == SLOT_A ? META_FLAG_BAD_A : META_FLAG_BAD_B))

typedef struct {
    uint32_t magic;           /* META_MAGIC                                   */
    uint32_t seq;             /* +1 on every write; highest valid copy wins   */
    uint8_t  active_slot;     /* SLOT_A / SLOT_B - last confirmed image        */
    uint8_t  pending_slot;    /* SLOT_NONE or the slot waiting for trial       */
    uint8_t  trial_count;     /* boots of the pending image so far             */
    uint8_t  flags;           /* META_FLAG_*                                   */
    uint32_t active_version;  /* fw_version of the active image                */
    uint32_t min_version;     /* anti-rollback floor                           */
    uint32_t reserved[4];
    uint32_t crc32;           /* CRC-32 over all bytes before this field       */
} boot_meta_t;

_Static_assert(sizeof(boot_meta_t) == 40, "metadata record layout");

/* Fresh record: no pending image, zero versions, reserved fields zero. */
void meta_init(boot_meta_t *m);

/* Newest valid copy -> *out. SB_ERR_NO_META if neither copy is valid. */
int meta_read(boot_meta_t *out);

/* Read one copy (0 = A, 1 = B). SB_OK only if that copy is valid. */
int meta_read_copy(uint8_t copy, boot_meta_t *out);

/* Power-safe write. Sets magic, seq and crc32 in *m itself. */
int meta_write(boot_meta_t *m);

/* Called by a healthy application: "the image I am running is good".
 * Promotes a pending (trial) image to active and raises the anti-rollback
 * floor to its version. Writes flash only if something changes. */
int meta_confirm(uint8_t running_slot);

#endif
