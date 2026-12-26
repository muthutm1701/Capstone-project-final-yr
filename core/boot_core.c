#include <string.h>
#include <inttypes.h>
#include "boot_core.h"
#include "image.h"
#include "meta.h"
#include "verify.h"
#include "port.h"

const char *boot_why_str(boot_why_t why)
{
    switch (why) {
    case BOOT_WHY_NORMAL:   return "NORMAL";
    case BOOT_WHY_TRIAL:    return "TRIAL";
    case BOOT_WHY_FACTORY:  return "FACTORY";
    case BOOT_WHY_FALLBACK: return "FALLBACK";
    default:                return "RECOVERY";
    }
}

/* Structure + version policy + crypto for one slot.
 * min_version : anti-rollback floor (fw_version must be >= it)
 * newer_than  : if require_newer, fw_version must be > this (updates only)
 * The version fields are checked before the slow crypto; rejecting on an
 * unverified field is safe, accepting is only done after the signature. */
static int check_slot(const boot_config_t *cfg, uint8_t slot, uint32_t min_version,
                      int require_newer, uint32_t newer_than, verify_info_t *vi)
{
    const image_header_t *h = image_header(slot);
    int err;

    memset(vi, 0, sizeof *vi);
    err = image_check_header(h, slot);
    if (err != SB_OK)
        return err;
    if (h->fw_version < min_version)
        return SB_ERR_ROLLBACK;
    if (require_newer && h->fw_version <= newer_than)
        return SB_ERR_ROLLBACK;
#ifdef SB_ABLATION_NAIVE_ORDER
    vi->fw_version = h->fw_version;   /* header looks fine: boot it unverified */
    return SB_OK;
#else
    return verify_image(slot, cfg->public_key, vi);
#endif
}

static void set_jump(boot_decision_t *d, boot_why_t why, uint8_t slot, const verify_info_t *vi)
{
    d->action = BOOT_ACT_JUMP;
    d->why = why;
    d->slot = slot;
    d->vtor = slot_base(slot) + IMAGE_HEADER_AREA;
    d->fw_version = vi->fw_version;
    d->sig_us = vi->sig_us;
    d->hash_us = vi->hash_us;
    d->verify_us = vi->total_us;
}

/* The one-line boot report (requirement R7). Machine-parseable key=value. */
static void log_report(const boot_decision_t *d)
{
    port_log("BOOT slot=%c v=%" PRIu32 " why=%s try=%u reset=%s sig_us=%" PRIu32
             " hash_us=%" PRIu32 " verify_us=%" PRIu32 "\n",
             slot_name(d->slot), d->fw_version, boot_why_str(d->why), (unsigned)d->trial,
             sb_reset_reason_str(d->reset_reason), d->sig_us, d->hash_us, d->verify_us);
}

/* First boot / no valid metadata: pick the valid image with the highest
 * version and create metadata with the floor at that version. */
static void boot_factory(const boot_config_t *cfg, boot_decision_t *d)
{
    verify_info_t vi[2];
    uint8_t best = SLOT_NONE;
    boot_meta_t m;

    for (uint8_t s = SLOT_A; s <= SLOT_B; s++) {
        if (check_slot(cfg, s, 0, 0, 0, &vi[s]) != SB_OK)
            continue;
        if (best == SLOT_NONE || vi[s].fw_version > vi[best].fw_version)
            best = s;
    }
    if (best == SLOT_NONE) {
        port_log("FACTORY no valid image in either slot\n");
        return;   /* d->action stays RECOVERY */
    }

    meta_init(&m);
    m.active_slot = best;
    m.active_version = vi[best].fw_version;
    m.min_version = vi[best].fw_version;
    d->events |= BOOT_EV_FACTORY;
    if (meta_write(&m) != SB_OK) {
        d->events |= BOOT_EV_META_ERR;
        port_log("META write failed (factory)\n");
    }
    set_jump(d, BOOT_WHY_FACTORY, best, &vi[best]);
}

void boot_run(const boot_config_t *cfg, boot_decision_t *d)
{
    boot_meta_t m;
    verify_info_t vi;
    uint8_t other;
    int err;

    memset(d, 0, sizeof *d);
    d->action = BOOT_ACT_RECOVERY;
    d->slot = SLOT_NONE;
    d->reset_reason = port_reset_reason();

    if (meta_read(&m) != SB_OK) {
        boot_factory(cfg, d);
        log_report(d);
        return;
    }

    /* 1. An update is waiting for its trial boot. */
    if (m.pending_slot != SLOT_NONE) {
        uint8_t p = m.pending_slot;

        if (p == m.active_slot)
            err = SB_ERR_STATE;
        else
            err = check_slot(cfg, p, m.min_version, 1, m.active_version, &vi);

        if (err != SB_OK) {
            d->events |= BOOT_EV_REJECT;
            d->reject_err = err;
            port_log("REJECT slot=%c err=%s\n", slot_name(p), sb_err_str(err));
            m.pending_slot = SLOT_NONE;
            m.trial_count = 0;
            if (meta_write(&m) != SB_OK)
                d->events |= BOOT_EV_META_ERR;
        } else if (m.trial_count >= SB_MAX_TRIALS) {
            /* Genuine but never confirmed itself: give up on it. */
            d->events |= BOOT_EV_ROLLBACK;
            port_log("ROLLBACK slot=%c v=%" PRIu32 " after %u trials\n",
                     slot_name(p), vi.fw_version, (unsigned)m.trial_count);
            m.pending_slot = SLOT_NONE;
            m.trial_count = 0;
            m.flags |= META_FLAG_BAD(p);
            if (meta_write(&m) != SB_OK)
                d->events |= BOOT_EV_META_ERR;
        } else {
            /* Count the trial BEFORE jumping: if the app hangs or power is
             * lost, the next boot already sees the increased count. */
            m.trial_count++;
            if (meta_write(&m) == SB_OK) {
                set_jump(d, BOOT_WHY_TRIAL, p, &vi);
                d->trial = m.trial_count;
                log_report(d);
                return;
            }
            /* Without a stored trial count a crashing image could be retried
             * forever, so never trial-boot if the counter cannot be saved. */
            d->events |= BOOT_EV_META_ERR;
            port_log("META write failed, trial skipped\n");
            if (meta_read(&m) != SB_OK) {
                log_report(d);
                return;
            }
        }
    }

    /* 2. Normal boot of the active (confirmed) image. */
    err = check_slot(cfg, m.active_slot, m.min_version, 0, 0, &vi);
    if (err == SB_OK) {
        set_jump(d, BOOT_WHY_NORMAL, m.active_slot, &vi);
        log_report(d);
        return;
    }
    d->events |= BOOT_EV_ACTIVE_BAD;
    d->active_err = err;
    port_log("ACTIVE slot=%c invalid err=%s\n", slot_name(m.active_slot), sb_err_str(err));

    /* 3. Active image broken: try the other slot, still enforcing the floor,
     *    and never a slot whose image was rolled back. */
    other = slot_other(m.active_slot);
    if (m.flags & META_FLAG_BAD(other)) {
        err = SB_ERR_STATE;
    } else {
        err = check_slot(cfg, other, m.min_version, 0, 0, &vi);
    }
    if (err == SB_OK) {
        m.active_slot = other;
        m.active_version = vi.fw_version;
        m.pending_slot = SLOT_NONE;
        m.trial_count = 0;
        d->events |= BOOT_EV_FALLBACK;
        if (meta_write(&m) != SB_OK)
            d->events |= BOOT_EV_META_ERR;
        set_jump(d, BOOT_WHY_FALLBACK, other, &vi);
        log_report(d);
        return;
    }
    port_log("OTHER slot=%c unusable err=%s\n", slot_name(other), sb_err_str(err));

    /* 4. Nothing bootable. Security over availability (handoff 8.4). */
    log_report(d);
}
