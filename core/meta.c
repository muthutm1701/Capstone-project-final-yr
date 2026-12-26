#include <stddef.h>
#include <string.h>
#include "meta.h"
#include "crc32.h"
#include "image.h"
#include "port.h"

#define META_CRC_LEN ((uint32_t)offsetof(boot_meta_t, crc32))

static uint32_t meta_addr(uint8_t copy)   { return copy == 0 ? SB_META_A_ADDR : SB_META_B_ADDR; }
static uint32_t meta_sector(uint8_t copy) { return copy == 0 ? SB_META_A_SECTOR : SB_META_B_SECTOR; }

static int meta_is_valid(const boot_meta_t *m)
{
    if (m->magic != META_MAGIC)
        return 0;
#ifndef SB_ABLATION_NO_META_CRC
    if (crc32_compute(m, META_CRC_LEN) != m->crc32)
        return 0;     /* torn / interrupted write leaves a bad CRC */
#endif
    if (!slot_valid(m->active_slot))
        return 0;
    if (m->pending_slot != SLOT_NONE && !slot_valid(m->pending_slot))
        return 0;
    return 1;
}

void meta_init(boot_meta_t *m)
{
    memset(m, 0, sizeof *m);
    m->magic = META_MAGIC;
    m->active_slot = SLOT_A;
    m->pending_slot = SLOT_NONE;
}

int meta_read_copy(uint8_t copy, boot_meta_t *out)
{
    /* memcpy, not a pointer cast: the copy in RAM is safe to modify. */
    memcpy(out, port_flash_ptr(meta_addr(copy)), sizeof *out);
    return meta_is_valid(out) ? SB_OK : SB_ERR_NO_META;
}

int meta_read(boot_meta_t *out)
{
    boot_meta_t a, b;
    int va = meta_read_copy(0, &a) == SB_OK;
#ifdef SB_ABLATION_SINGLE_META
    int vb = 0;
    (void)b;
#else
    int vb = meta_read_copy(1, &b) == SB_OK;
#endif

    if (!va && !vb)
        return SB_ERR_NO_META;
    if (va && (!vb || a.seq >= b.seq))
        *out = a;
    else
        *out = b;
    return SB_OK;
}

int meta_write(boot_meta_t *m)
{
    boot_meta_t a, b;
    int va = meta_read_copy(0, &a) == SB_OK;
    int vb = meta_read_copy(1, &b) == SB_OK;
    uint32_t max_seq = 0;
    uint8_t target;

    if (va)
        max_seq = a.seq;
    if (vb && b.seq > max_seq)
        max_seq = b.seq;
    if (max_seq == 0xFFFFFFFFu)
        return SB_ERR_STATE;   /* unreachable in practice (flash endurance) */

    /* Overwrite the invalid copy, otherwise the older one. The newest valid
     * copy is never touched, so it survives a power cut during this write. */
    if (!va)
        target = 0;
    else if (!vb)
        target = 1;
    else
        target = (a.seq <= b.seq) ? 0 : 1;
#ifdef SB_ABLATION_SINGLE_META
    target = 0;     /* one copy only: always erase the record we depend on */
#endif

    m->magic = META_MAGIC;
    m->seq = max_seq + 1u;
    memset(m->reserved, 0, sizeof m->reserved);
    m->crc32 = crc32_compute(m, META_CRC_LEN);

    if (port_flash_erase_sector(meta_sector(target)) != 0)
        return SB_ERR_FLASH;
    /* The CRC is the last word, so an interrupted write leaves it wrong
     * (still 0xFFFFFFFF or partly programmed) and the copy is ignored. */
    if (port_flash_write(meta_addr(target), m, sizeof *m) != 0)
        return SB_ERR_FLASH;
    if (memcmp(port_flash_ptr(meta_addr(target)), m, sizeof *m) != 0)
        return SB_ERR_FLASH;
    return SB_OK;
}

int meta_confirm(uint8_t running_slot)
{
    boot_meta_t m;
    uint32_t v;
    int err;

    if (!slot_valid(running_slot))
        return SB_ERR_ARG;
    err = meta_read(&m);
    if (err != SB_OK)
        return err;
    /* The bootloader verified this image before jumping to it. */
    v = image_header(running_slot)->fw_version;

    if (m.pending_slot == running_slot) {
        /* Trial passed: promote. The anti-rollback floor rises only here. */
        m.active_slot = running_slot;
        m.active_version = v;
        if (v > m.min_version)
            m.min_version = v;
        m.pending_slot = SLOT_NONE;
        m.trial_count = 0;
        m.flags &= (uint8_t)~META_FLAG_BAD(running_slot);
        return meta_write(&m);
    }
    if (m.active_slot == running_slot) {
        /* Already active. Raise the floor if this image is newer than it
         * (happens after a recovery-mode install). Otherwise nothing to do. */
        if (m.pending_slot == SLOT_NONE && v > m.min_version) {
            m.min_version = v;
            m.active_version = v;
            return meta_write(&m);
        }
        return SB_OK;
    }
    return SB_ERR_STATE;   /* running a slot that is neither active nor pending */
}
