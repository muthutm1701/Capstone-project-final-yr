#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "simlib.h"
#include "image.h"
#include "meta.h"
#include "proto.h"
#include "port_sim.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

void sim_key_from_seed(sim_key_t *k, uint8_t seed_byte)
{
    uint8_t seed[32];
    memset(seed, seed_byte, sizeof seed);
    crypto_ed25519_key_pair(k->sk, k->pk, seed);   /* wipes 'seed' */
}

void sim_make_body(uint8_t *buf, uint32_t size, uint32_t version, uint8_t slot, uint32_t behaviour)
{
    uint32_t vtor = slot_base(slot) + IMAGE_HEADER_AREA;
    uint64_t x = 0x1234567ull * (version + 1u) + slot;

    for (uint32_t i = 0; i < size; i++) {        /* deterministic filler */
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        buf[i] = (uint8_t)x;
    }
    if (size >= 16) {
        put_le32(&buf[0], 0x20020000u);          /* initial SP: top of SRAM */
        put_le32(&buf[4], vtor + 0x101u);        /* reset vector (Thumb bit) */
        put_le32(&buf[8], SIM_APP_MAGIC);
        put_le32(&buf[12], behaviour);
    }
}

uint32_t sim_make_image(uint8_t *out, uint32_t cap, const uint8_t *body, uint32_t body_len,
                        uint32_t version, uint8_t slot, const sim_key_t *key)
{
    image_header_t h;
    uint32_t total = IMAGE_HEADER_AREA + body_len;

    if (cap < total)
        return 0;
    memset(&h, 0, sizeof h);
    h.magic = IMAGE_MAGIC;
    h.header_version = IMAGE_HEADER_VERSION;
    h.fw_version = version;
    h.load_addr = slot_base(slot) + IMAGE_HEADER_AREA;
    h.body_size = body_len;
    h.flags = 0;
    crypto_sha512(h.body_sha512, body, body_len);
    crypto_ed25519_sign(h.signature, key->sk, (const uint8_t *)&h, SIGNED_HEADER_LEN);

    memset(out, 0xFF, IMAGE_HEADER_AREA);
    memcpy(out, &h, sizeof h);
    memcpy(out + IMAGE_HEADER_AREA, body, body_len);
    return total;
}

uint8_t *sim_new_image(uint32_t *len_out, uint32_t body_len, uint32_t version, uint8_t slot,
                       uint32_t behaviour, const sim_key_t *key)
{
    uint8_t *body = malloc(body_len);
    uint8_t *img = malloc(IMAGE_HEADER_AREA + body_len);
    if (!body || !img)
        abort();
    sim_make_body(body, body_len, version, slot, behaviour);
    *len_out = sim_make_image(img, IMAGE_HEADER_AREA + body_len, body, body_len, version, slot, key);
    free(body);
    return img;
}

int sim_provision(uint8_t slot, const uint8_t *img, uint32_t len)
{
    uint8_t pad[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    uint32_t whole = len & ~3u;

    if (len > SB_SLOT_SIZE || port_flash_erase_sector(slot_sector(slot)) != 0)
        return -1;
    if (port_flash_write(slot_base(slot), img, whole) != 0)
        return -1;
    if (len != whole) {
        memcpy(pad, img + whole, len - whole);
        if (port_flash_write(slot_base(slot) + whole, pad, 4) != 0)
            return -1;
    }
    return 0;
}

int sim_do_update(const uint8_t *img, uint32_t len, upd_policy_t policy, uint8_t running_slot,
                  const uint8_t *public_key)
{
    updater_t u;
    uint32_t body_len, off = 0;
    int err;

    if (len < IMAGE_HEADER_AREA)
        return SB_ERR_ARG;
    body_len = len - IMAGE_HEADER_AREA;
    err = updater_begin(&u, policy, running_slot, img, sizeof(image_header_t), public_key);
    if (err != SB_OK)
        return err;
    while (off < body_len) {
        uint32_t n = body_len - off < PROTO_CHUNK ? body_len - off : PROTO_CHUNK;
        err = updater_write(&u, off, img + IMAGE_HEADER_AREA + off, n);
        if (err != SB_OK)
            return err;
        off += n;
    }
    return updater_finish(&u, public_key);
}

sim_app_result_t sim_run_app(const boot_decision_t *d, int *confirm_err)
{
    const uint8_t *body = port_flash_ptr(d->vtor);
    uint32_t behaviour = SIM_APP_GOOD;
    int err = SB_OK;

    if (get_le32(&body[8]) == SIM_APP_MAGIC)
        behaviour = get_le32(&body[12]);
    if (behaviour == SIM_APP_BUGGY) {
        if (confirm_err)
            *confirm_err = SB_ERR_STATE;
        return APP_HUNG;
    }
    /* good app: self-test passed -> confirm (no flash write if already active) */
    err = meta_confirm(d->slot);
    if (confirm_err)
        *confirm_err = err;
    return APP_RUNNING;
}

void sim_hexdump_key(const char *name, const uint8_t *k, int n)
{
    printf("%s: ", name);
    for (int i = 0; i < n; i++)
        printf("%02x", k[i]);
    printf("\n");
}
