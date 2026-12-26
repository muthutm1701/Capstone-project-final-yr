/*
 * verify.h - cryptographic image verification (Ed25519 + SHA-512, Monocypher).
 */
#ifndef VERIFY_H
#define VERIFY_H

#include <stdint.h>
#include "image.h"

typedef struct {
    uint32_t fw_version;
    uint32_t sig_us;     /* time for the Ed25519 check of the 96 header bytes */
    uint32_t hash_us;    /* time for SHA-512 over the body (read from flash)  */
    uint32_t total_us;
} verify_info_t;

/* Ed25519 check of header bytes [0x00..0x60) with the given public key.
 * 'hdr' may point into flash or to a RAM copy. */
int verify_header_signature(const image_header_t *hdr, const uint8_t public_key[32]);

/* SHA-512 of 'body' (hdr->body_size bytes) compared with hdr->body_sha512. */
int verify_body_hash(const image_header_t *hdr, const uint8_t *body);

/* Full check of the image stored in 'slot': structure, signature, body hash.
 * Version policy (anti-rollback) is NOT checked here - see boot_core.c.
 * 'info' may be NULL. */
int verify_image(uint8_t slot, const uint8_t public_key[32], verify_info_t *info);

#endif
