#include <string.h>
#include "updater.h"
#include "image.h"
#include "meta.h"
#include "verify.h"
#include "port.h"

int updater_select_target(upd_policy_t policy, uint8_t running_slot, uint8_t *target)
{
    boot_meta_t m;
    int has_meta = meta_read(&m) == SB_OK;

    if (policy == UPD_POLICY_UPDATE) {
        if (!slot_valid(running_slot))
            return SB_ERR_ARG;
        if (!has_meta)
            return SB_ERR_NO_META;
        /* Running an unconfirmed (trial) image: the only other slot holds the
         * known-good fallback, which must not be erased. Confirm first. */
        if (m.pending_slot == running_slot)
            return SB_ERR_BUSY;
        *target = slot_other(running_slot);
    } else {
        *target = has_meta ? slot_other(m.active_slot) : SLOT_A;
    }

    /* R3: never erase the active (last confirmed) slot during an update. */
    if (has_meta && *target == m.active_slot)
        return SB_ERR_STATE;
    return SB_OK;
}

int updater_begin(updater_t *u, upd_policy_t policy, uint8_t running_slot,
                  const uint8_t *hdr, uint32_t hdr_len, const uint8_t public_key[32])
{
    image_header_t h;
    boot_meta_t m;
    uint8_t target;
    int err;

    memset(u, 0, sizeof *u);
    if (hdr_len < sizeof h)
        return SB_ERR_ARG;
    memcpy(&h, hdr, sizeof h);

    err = updater_select_target(policy, running_slot, &target);
    if (err != SB_OK)
        return err;

    /* Early checks, all before touching flash, so a bad image never costs
     * us the erase of the inactive slot. */
    err = image_check_header(&h, target);
    if (err != SB_OK)
        return err;
    if (meta_read(&m) == SB_OK) {
        if (h.fw_version < m.min_version)
            return SB_ERR_ROLLBACK;
        if (policy == UPD_POLICY_UPDATE && h.fw_version <= m.active_version)
            return SB_ERR_ROLLBACK;
    }
    err = verify_header_signature(&h, public_key);
    if (err != SB_OK)
        return err;

    if (port_flash_erase_sector(slot_sector(target)) != 0)
        return SB_ERR_FLASH;
    /* Only the 0xA0 field bytes are written; the padding up to 0x200 is
     * already 0xFF after the erase. */
    if (port_flash_write(slot_base(target), &h, sizeof h) != 0)
        return SB_ERR_FLASH;
#ifdef SB_ABLATION_NAIVE_ORDER
    /* naive order: announce the new image before its body is written */
    if (policy == UPD_POLICY_UPDATE && meta_read(&m) == SB_OK) {
        m.pending_slot = target;
        m.trial_count = 0;
        if (meta_write(&m) != SB_OK)
            return SB_ERR_FLASH;
    }
#endif

    u->state = UPD_RECEIVING;
    u->policy = policy;
    u->target_slot = target;
    u->body_size = h.body_size;
    u->fw_version = h.fw_version;
    return SB_OK;
}

int updater_write(updater_t *u, uint32_t offset, const uint8_t *data, uint32_t len)
{
    uint32_t addr, whole, tail;

    if (u->state != UPD_RECEIVING)
        return SB_ERR_STATE;
    if (len == 0 || offset + len < offset || offset + len > u->body_size)
        return SB_ERR_SIZE;

    addr = slot_base(u->target_slot) + IMAGE_HEADER_AREA + offset;
    if (offset != u->written) {
        /* A chunk we already have, sent again because our ACK was lost. */
        if (offset + len <= u->written && memcmp(port_flash_ptr(addr), data, len) == 0)
            return SB_OK;
        return SB_ERR_STATE;
    }

    whole = len & ~3u;
    tail = len - whole;
    if (tail != 0 && offset + len != u->body_size)
        return SB_ERR_ARG;            /* only the final chunk may be ragged */

    if (whole != 0 && port_flash_write(addr, data, whole) != 0)
        return SB_ERR_FLASH;
    if (tail != 0) {
        uint8_t w[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
        memcpy(w, data + whole, tail);
        if (port_flash_write(addr + whole, w, 4) != 0)
            return SB_ERR_FLASH;
    }
    u->written += len;
    return SB_OK;
}

int updater_finish(updater_t *u, const uint8_t public_key[32])
{
    verify_info_t vi;
    boot_meta_t m;
    int err;

    if (u->state != UPD_RECEIVING || u->written != u->body_size)
        return SB_ERR_STATE;

    /* Verify what is actually in flash, not what we think we wrote. */
    err = verify_image(u->target_slot, public_key, &vi);
    if (err != SB_OK) {
        u->state = UPD_IDLE;
        return err;
    }

    if (meta_read(&m) != SB_OK) {
        if (u->policy == UPD_POLICY_UPDATE) {
            u->state = UPD_IDLE;
            return SB_ERR_NO_META;
        }
        meta_init(&m);
        m.min_version = vi.fw_version;
    }

    if (u->policy == UPD_POLICY_UPDATE) {
        m.pending_slot = u->target_slot;      /* bootloader will trial it */
        m.trial_count = 0;
    } else {
        m.active_slot = u->target_slot;       /* recovery: install directly */
        m.active_version = vi.fw_version;
        m.pending_slot = SLOT_NONE;
        m.trial_count = 0;
    }
    m.flags &= (uint8_t)~META_FLAG_BAD(u->target_slot);

    /* The last step. Power loss before it: old state, new image ignored.
     * Power loss during it: the other metadata copy still holds old state. */
    err = meta_write(&m);
    u->state = (err == SB_OK) ? UPD_DONE : UPD_IDLE;
    return err;
}
