#include <string.h>
#include "verify.h"
#include "port.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

int verify_header_signature(const image_header_t *hdr, const uint8_t public_key[32])
{
    /* crypto_ed25519_check() = standard RFC 8032 Ed25519 (SHA-512 inside),
     * matching Python's cryptography library. Returns 0 when valid. */
    if (crypto_ed25519_check(hdr->signature, public_key,
                             (const uint8_t *)hdr, SIGNED_HEADER_LEN) != 0)
        return SB_ERR_SIGNATURE;
    return SB_OK;
}

int verify_body_hash(const image_header_t *hdr, const uint8_t *body)
{
    uint8_t h[64];
    /* On STM32 'body' is a pointer straight into memory-mapped flash, so the
     * hash streams through the image without copying it into SRAM. */
    crypto_sha512(h, body, hdr->body_size);
    if (crypto_verify64(h, hdr->body_sha512) != 0)
        return SB_ERR_HASH;
    return SB_OK;
}

int verify_image(uint8_t slot, const uint8_t public_key[32], verify_info_t *info)
{
    verify_info_t local;
    verify_info_t *vi = info ? info : &local;
    const image_header_t *hdr;
    uint32_t t0, t1, t2;
    int err;

    memset(vi, 0, sizeof *vi);
    if (!slot_valid(slot))
        return SB_ERR_ARG;
    hdr = image_header(slot);
    err = image_check_header(hdr, slot);
    if (err != SB_OK)
        return err;
    vi->fw_version = hdr->fw_version;

    t0 = port_time_us();
    err = verify_header_signature(hdr, public_key);
    t1 = port_time_us();
    vi->sig_us = t1 - t0;
    if (err != SB_OK) {
        vi->total_us = vi->sig_us;
        return err;
    }

    err = verify_body_hash(hdr, port_flash_ptr(slot_base(slot) + IMAGE_HEADER_AREA));
    t2 = port_time_us();
    vi->hash_us = t2 - t1;
    vi->total_us = t2 - t0;
    return err;
}
