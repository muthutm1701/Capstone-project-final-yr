/*
 * sb_common.h - error codes, slot helpers and small utilities shared by all
 * core modules. Pure C, no hardware access.
 */
#ifndef SB_COMMON_H
#define SB_COMMON_H

#include <stdint.h>
#include "sb_config.h"

/* Error codes. 0 = success. Also sent as the NACK reason in the UART protocol,
 * so the numeric values are part of the protocol: only append new ones. */
typedef enum {
    SB_OK = 0,
    SB_ERR_ARG,          /* bad argument / malformed request            */
    SB_ERR_FLASH,        /* flash erase/write failed or read-back differs */
    SB_ERR_NO_META,      /* no valid metadata copy                      */
    SB_ERR_MAGIC,        /* image header magic wrong (empty/garbage slot) */
    SB_ERR_HDR_VERSION,  /* unknown header format version               */
    SB_ERR_LOAD_ADDR,    /* image linked for the other slot             */
    SB_ERR_SIZE,         /* body size zero / too large                  */
    SB_ERR_SIGNATURE,    /* Ed25519 signature over the header invalid   */
    SB_ERR_HASH,         /* SHA-512 of body does not match header        */
    SB_ERR_ROLLBACK,     /* version below floor or not newer than active */
    SB_ERR_STATE,        /* operation not valid in the current state     */
    SB_ERR_BUSY,         /* update refused: running image not confirmed  */
    SB_ERR__COUNT
} sb_err_t;

#define SLOT_A    0u
#define SLOT_B    1u
#define SLOT_NONE 0xFFu

static inline int slot_valid(uint8_t slot) { return slot == SLOT_A || slot == SLOT_B; }

static inline uint8_t slot_other(uint8_t slot) { return slot == SLOT_A ? SLOT_B : SLOT_A; }

static inline uint32_t slot_base(uint8_t slot)
{
    return slot == SLOT_A ? SB_SLOT_A_BASE : SB_SLOT_B_BASE;
}

static inline uint32_t slot_sector(uint8_t slot)
{
    return slot == SLOT_A ? SB_SLOT_A_SECTOR : SB_SLOT_B_SECTOR;
}

static inline char slot_name(uint8_t slot)
{
    return slot == SLOT_A ? 'A' : (slot == SLOT_B ? 'B' : '-');
}

/* Little-endian helpers (used by the image format and the UART protocol). */
static inline uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

const char *sb_err_str(int err);
const char *sb_reset_reason_str(uint32_t reason_mask);

#endif /* SB_COMMON_H */
