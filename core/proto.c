#include <string.h>
#include "proto.h"

enum { ST_HUNT = 0, ST_TYPE, ST_SEQ0, ST_SEQ1, ST_LEN0, ST_LEN1, ST_PAYLOAD, ST_CRC0, ST_CRC1 };

uint16_t crc16_ccitt(const uint8_t *data, uint32_t len, uint16_t crc)
{
    while (len--) {
        crc ^= (uint16_t)(*data++) << 8;
        for (int bit = 0; bit < 8; bit++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
    }
    return crc;
}

uint32_t proto_encode(const proto_frame_t *f, uint8_t *out, uint32_t cap)
{
    uint32_t n = (uint32_t)f->len + PROTO_OVERHEAD;
    uint16_t crc;

    if (f->len > PROTO_MAX_PAYLOAD || cap < n)
        return 0;
    out[0] = PROTO_SOF;
    out[1] = f->type;
    out[2] = (uint8_t)f->seq;
    out[3] = (uint8_t)(f->seq >> 8);
    out[4] = (uint8_t)f->len;
    out[5] = (uint8_t)(f->len >> 8);
    memcpy(&out[6], f->payload, f->len);
    crc = crc16_ccitt(&out[1], 5u + f->len, 0xFFFFu);
    out[6 + f->len] = (uint8_t)crc;
    out[7 + f->len] = (uint8_t)(crc >> 8);
    return n;
}

void proto_parser_init(proto_parser_t *p)
{
    memset(p, 0, sizeof *p);
    p->state = ST_HUNT;
}

int proto_parser_feed(proto_parser_t *p, uint8_t b)
{
    if (p->state != ST_HUNT && p->state < ST_CRC0)
        p->crc = crc16_ccitt(&b, 1, p->crc);

    switch (p->state) {
    case ST_HUNT:
        if (b == PROTO_SOF) {
            p->crc = 0xFFFFu;
            p->state = ST_TYPE;
        }
        break;
    case ST_TYPE: p->f.type = b; p->state = ST_SEQ0; break;
    case ST_SEQ0: p->f.seq = b; p->state = ST_SEQ1; break;
    case ST_SEQ1: p->f.seq |= (uint16_t)(b << 8); p->state = ST_LEN0; break;
    case ST_LEN0: p->f.len = b; p->state = ST_LEN1; break;
    case ST_LEN1:
        p->f.len |= (uint16_t)(b << 8);
        p->idx = 0;
        if (p->f.len > PROTO_MAX_PAYLOAD)
            p->state = ST_HUNT;            /* impossible length: resync */
        else
            p->state = p->f.len ? ST_PAYLOAD : ST_CRC0;
        break;
    case ST_PAYLOAD:
        p->f.payload[p->idx++] = b;
        if (p->idx >= p->f.len)
            p->state = ST_CRC0;
        break;
    case ST_CRC0: p->crc_rx = b; p->state = ST_CRC1; break;
    case ST_CRC1:
        p->crc_rx |= (uint16_t)(b << 8);
        p->state = ST_HUNT;
        return (p->crc_rx == p->crc) ? 1 : -1;
    default:
        p->state = ST_HUNT;
        break;
    }
    return 0;
}
