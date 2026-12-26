/*
 * image.h - signed firmware image format (handoff Section 7.1).
 *
 *   slot + 0x000 : image_header_t (0xA0 bytes of fields, 0xFF padding to 0x200)
 *   slot + 0x200 : application body (its vector table comes first)
 *
 * signature = Ed25519(private_key, header bytes [0x000 .. 0x060))
 * and those 0x60 bytes include body_sha512, so the signature covers the body too.
 */
#ifndef IMAGE_H
#define IMAGE_H

#include <stdint.h>
#include "sb_common.h"

#define IMAGE_MAGIC           0x4D494253u   /* "SBIM" little-endian */
#define IMAGE_HEADER_VERSION  1u
#define IMAGE_HEADER_AREA     0x200u
#define SIGNED_HEADER_LEN     0x60u
#define IMAGE_MAX_BODY        (SB_SLOT_SIZE - IMAGE_HEADER_AREA)   /* 0x1FE00 */
#define IMAGE_MIN_BODY        8u            /* at least initial SP + reset vector */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t header_version;
    uint32_t fw_version;
    uint32_t load_addr;        /* = slot_base + 0x200 (vector table address) */
    uint32_t body_size;
    uint32_t flags;
    uint8_t  reserved[8];
    uint8_t  body_sha512[64];
    uint8_t  signature[64];
} image_header_t;

_Static_assert(sizeof(image_header_t) == 0xA0, "header layout");

/* Header of the image currently stored in a slot (points straight into flash). */
const image_header_t *image_header(uint8_t slot);

/* Cheap structural checks only (no crypto): magic, header version,
 * load_addr matches the slot, body size in range. Returns SB_OK or SB_ERR_*. */
int image_check_header(const image_header_t *hdr, uint8_t slot);

#endif
