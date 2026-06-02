/*
 * proto.c -- Beehive wire protocol codec.
 */

#include "proto.h"
#include <string.h>

uint16_t beehive_crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;
    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                                 : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static inline size_t emit_escaped(uint8_t *dst, size_t cap, size_t pos, uint8_t b)
{
    if (b == FRAME_DELIM || b == FRAME_ESC) {
        if (pos + 2 > cap) return 0;
        dst[pos++] = FRAME_ESC;
        dst[pos++] = b ^ ESC_XOR;
    } else {
        if (pos + 1 > cap) return 0;
        dst[pos++] = b;
    }
    return pos;
}

size_t beehive_pack(uint8_t cmd, const uint8_t *payload, size_t len,
                    uint8_t *out, size_t cap)
{
    if (len > MAX_PAYLOAD || cap < 4) {
        return 0;
    }

    /* Build body in a temp buffer: cmd, len, payload..., crc16(LSB, MSB) */
    uint8_t body[MAX_RAW_FRAME];
    body[0] = cmd;
    body[1] = (uint8_t)len;
    if (len) memcpy(&body[2], payload, len);
    uint16_t crc = beehive_crc16(body, 2 + len);
    body[2 + len + 0] = (uint8_t)(crc & 0xFF);
    body[2 + len + 1] = (uint8_t)((crc >> 8) & 0xFF);

    /* Frame body with delimiters + escapes */
    size_t pos = 0;
    if (pos >= cap) return 0;
    out[pos++] = FRAME_DELIM;
    for (size_t i = 0; i < 2 + len + 2; i++) {
        pos = emit_escaped(out, cap, pos, body[i]);
        if (pos == 0) return 0;
    }
    if (pos >= cap) return 0;
    out[pos++] = FRAME_DELIM;
    return pos;
}

void beehive_decoder_init(beehive_decoder_t *d, beehive_on_frame_cb cb)
{
    memset(d, 0, sizeof(*d));
    d->cb = cb;
}

void beehive_decoder_feed(beehive_decoder_t *d, uint8_t b)
{
    if (b == FRAME_DELIM) {
        if (d->in_frame && d->len >= 4) {
            /* Validate length + CRC */
            uint8_t cmd = d->buf[0];
            uint8_t ln  = d->buf[1];
            if ((size_t)d->len == 2u + ln + 2u) {
                uint16_t crc_rx = (uint16_t)d->buf[d->len - 2] |
                                  ((uint16_t)d->buf[d->len - 1] << 8);
                uint16_t crc_calc = beehive_crc16(d->buf, d->len - 2);
                if (crc_rx == crc_calc && d->cb) {
                    d->cb(cmd, &d->buf[2], ln);
                }
            }
        }
        d->in_frame = 1;
        d->escape = 0;
        d->len = 0;
        return;
    }
    if (!d->in_frame) return;
    if (d->len >= MAX_RAW_FRAME) {
        /* Overrun -- resync on next delimiter */
        d->in_frame = 0;
        return;
    }
    if (d->escape) {
        d->buf[d->len++] = b ^ ESC_XOR;
        d->escape = 0;
    } else if (b == FRAME_ESC) {
        d->escape = 1;
    } else {
        d->buf[d->len++] = b;
    }
}
