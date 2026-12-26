#include <string.h>
#include "proto_dev.h"
#include "image.h"
#include "meta.h"

void proto_dev_init(proto_dev_t *d, upd_policy_t policy, uint8_t running_slot,
                    const uint8_t *public_key)
{
    memset(d, 0, sizeof *d);
    d->policy = policy;
    d->running_slot = running_slot;
    d->public_key = public_key;
}

static void ack(proto_frame_t *rs, const proto_frame_t *rq)
{
    rs->type = PROTO_T_ACK;
    rs->seq = rq->seq;
    rs->len = 0;
}

static void nack(proto_frame_t *rs, const proto_frame_t *rq, int err)
{
    rs->type = PROTO_T_NACK;
    rs->seq = rq->seq;
    rs->payload[0] = (uint8_t)err;
    rs->len = 1;
}

static void build_info(proto_dev_t *d, proto_frame_t *rs)
{
    boot_meta_t m;
    uint8_t target = SLOT_NONE;
    int has_meta = meta_read(&m) == SB_OK;
    int terr = updater_select_target(d->policy, d->running_slot, &target);
    uint8_t *p = rs->payload;

    memset(p, 0, INFO_LEN);
    p[0] = PROTO_VERSION;
    p[1] = d->running_slot;
    p[2] = (terr == SB_OK) ? target : SLOT_NONE;
    p[3] = has_meta ? m.active_slot : SLOT_NONE;
    p[4] = has_meta ? m.pending_slot : SLOT_NONE;
    p[5] = has_meta ? m.trial_count : 0;
    p[6] = (uint8_t)d->policy;
    p[7] = (uint8_t)terr;
    put_le32(&p[8], has_meta ? m.active_version : 0);
    put_le32(&p[12], has_meta ? m.min_version : 0);
    put_le32(&p[16], slot_valid(d->running_slot) ? image_header(d->running_slot)->fw_version : 0);
    rs->len = INFO_LEN;
}

int proto_dev_handle(proto_dev_t *d, const proto_frame_t *rq, proto_frame_t *rs)
{
    int err;

    switch (rq->type) {
    case PROTO_T_INFO:
        ack(rs, rq);
        build_info(d, rs);
        return 0;

    case PROTO_T_START:
        err = updater_begin(&d->upd, d->policy, d->running_slot, rq->payload, rq->len,
                            d->public_key);
        if (err != SB_OK) {
            nack(rs, rq, err);
            return 0;
        }
        ack(rs, rq);
        rs->payload[0] = d->upd.target_slot;
        rs->len = 1;
        return 0;

    case PROTO_T_DATA: {
        uint32_t off;
        if (rq->len < 5) {
            nack(rs, rq, SB_ERR_ARG);
            return 0;
        }
        off = get_le32(rq->payload);
        err = updater_write(&d->upd, off, &rq->payload[4], (uint32_t)rq->len - 4u);
        if (err != SB_OK) {
            nack(rs, rq, err);
            put_le32(&rs->payload[1], d->upd.written);   /* where to resume */
            rs->len = 5;
            return 0;
        }
        ack(rs, rq);
        put_le32(rs->payload, d->upd.written);
        rs->len = 4;
        return 0;
    }

    case PROTO_T_END:
        err = updater_finish(&d->upd, d->public_key);
        if (err != SB_OK) {
            nack(rs, rq, err);
            return 0;
        }
        ack(rs, rq);
        put_le32(rs->payload, d->upd.fw_version);
        rs->len = 4;
        return (rq->len >= 1 && rq->payload[0] == 0) ? 0 : PROTO_DEV_RESET;

    case PROTO_T_RESET:
        ack(rs, rq);
        return PROTO_DEV_RESET;

    default:
        nack(rs, rq, SB_ERR_ARG);
        return 0;
    }
}
