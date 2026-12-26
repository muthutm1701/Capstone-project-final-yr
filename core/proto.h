/*
 * proto.h - framed UART update protocol (handoff 5.4), codec only.
 *
 *   0xA5 | type | seq (u16 LE) | len (u16 LE) | payload[len] | CRC-16 (u16 LE)
 *
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type..payload.
 * The receiver hunts for 0xA5, so text log lines (pure ASCII, never 0xA5)
 * can share the same UART with frames.
 *
 * Request types (host -> device) and their payloads:
 *   START  0x01  image header bytes [0x00..0xA0)
 *   DATA   0x02  offset (u32 LE) + up to PROTO_CHUNK body bytes
 *   END    0x03  [optional u8: 0 = do not reset afterwards]
 *   INFO   0x04  -
 *   RESET  0x05  -
 * Replies (device -> host), seq echoes the request:
 *   ACK    0x80  START: target slot | DATA: next offset (u32) | END: fw_version (u32)
 *                INFO: see proto_dev.c
 *   NACK   0x81  sb_err_t code (u8) [+ expected offset (u32) for DATA]
 */
#ifndef PROTO_H
#define PROTO_H

#include <stdint.h>

#define PROTO_SOF          0xA5u
#define PROTO_CHUNK        256u
#define PROTO_MAX_PAYLOAD  (4u + PROTO_CHUNK)
#define PROTO_OVERHEAD     8u     /* SOF + type + seq(2) + len(2) + crc(2) */
#define PROTO_MAX_FRAME    (PROTO_MAX_PAYLOAD + PROTO_OVERHEAD)
#define PROTO_VERSION      1u

enum {
    PROTO_T_START = 0x01,
    PROTO_T_DATA  = 0x02,
    PROTO_T_END   = 0x03,
    PROTO_T_INFO  = 0x04,
    PROTO_T_RESET = 0x05,
    PROTO_T_ACK   = 0x80,
    PROTO_T_NACK  = 0x81
};

typedef struct {
    uint8_t  type;
    uint16_t seq;
    uint16_t len;
    uint8_t  payload[PROTO_MAX_PAYLOAD];
} proto_frame_t;

typedef struct {
    uint8_t       state;
    uint16_t      idx;
    uint16_t      crc;      /* running CRC of received bytes */
    uint16_t      crc_rx;   /* CRC field from the wire        */
    proto_frame_t f;
} proto_parser_t;

/* CRC-16/CCITT-FALSE. Start with crc = 0xFFFF. "123456789" -> 0x29B1. */
uint16_t crc16_ccitt(const uint8_t *data, uint32_t len, uint16_t crc);

/* Serialise a frame. Returns bytes written, 0 if it does not fit / too long. */
uint32_t proto_encode(const proto_frame_t *f, uint8_t *out, uint32_t cap);

void proto_parser_init(proto_parser_t *p);

/* Feed one received byte. Returns 1 when p->f holds a complete frame with a
 * good CRC, -1 on a CRC error (frame dropped), 0 otherwise. */
int proto_parser_feed(proto_parser_t *p, uint8_t byte);

#endif
