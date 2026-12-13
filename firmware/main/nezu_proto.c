#include "nezu_proto.h"
#include <string.h>

enum {
    ST_MAGIC0 = 0,
    ST_MAGIC1,
    ST_TYPE,
    ST_SEQ,
    ST_LEN_LO,
    ST_LEN_HI,
    ST_PAYLOAD,
    ST_CRC_LO,
    ST_CRC_HI,
};

static uint16_t crc16_update(uint16_t crc, uint8_t byte)
{
    crc ^= ((uint16_t)byte << 8);
    for (int i = 0; i < 8; i++) {
        if (crc & 0x8000) {
            crc = (uint16_t)((crc << 1) ^ 0x1021);
        } else {
            crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t nezu_crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc = crc16_update(crc, data[i]);
    }
    return crc;
}

void nezu_parser_init(nezu_parser_t *p, nezu_frame_cb_t cb)
{
    memset(p, 0, sizeof(*p));
    p->on_frame = cb;
}

void nezu_parser_feed(nezu_parser_t *p, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        switch (p->state) {
        case ST_MAGIC0:
            if (b == NEZU_MAGIC_0) p->state = ST_MAGIC1;
            break;
        case ST_MAGIC1:
            if (b == NEZU_MAGIC_1) p->state = ST_TYPE;
            else if (b != NEZU_MAGIC_0) p->state = ST_MAGIC0;
            break;
        case ST_TYPE:
            p->msg_type = b;
            p->state = ST_SEQ;
            break;
        case ST_SEQ:
            p->seq = b;
            p->state = ST_LEN_LO;
            break;
        case ST_LEN_LO:
            p->expected_len = b;
            p->state = ST_LEN_HI;
            break;
        case ST_LEN_HI:
            p->expected_len |= ((uint16_t)b << 8);
            if (p->expected_len > NEZU_MAX_PAYLOAD) {
                p->state = ST_MAGIC0;
            } else if (p->expected_len == 0) {
                p->pos = 0;
                p->state = ST_CRC_LO;
            } else {
                p->pos = 0;
                p->state = ST_PAYLOAD;
            }
            break;
        case ST_PAYLOAD:
            p->buf[p->pos++] = b;
            if (p->pos >= p->expected_len) {
                p->buf[p->expected_len] = 0; /* NUL-terminate for JSON convenience */
                p->state = ST_CRC_LO;
            }
            break;
        case ST_CRC_LO:
            p->crc_lo = b;
            p->state = ST_CRC_HI;
            break;
        case ST_CRC_HI: {
            uint16_t rx_crc = (uint16_t)p->crc_lo | ((uint16_t)b << 8);
            uint8_t hdr[4] = {
                p->msg_type,
                p->seq,
                (uint8_t)(p->expected_len & 0xFF),
                (uint8_t)(p->expected_len >> 8),
            };
            uint16_t calc = 0xFFFF;
            for (int k = 0; k < 4; k++) calc = crc16_update(calc, hdr[k]);
            for (uint16_t k = 0; k < p->expected_len; k++) calc = crc16_update(calc, p->buf[k]);
            if (calc == rx_crc && p->on_frame) {
                p->on_frame(p->msg_type, p->seq, p->buf, p->expected_len);
            }
            p->state = ST_MAGIC0;
            break;
        }
        default:
            p->state = ST_MAGIC0;
            break;
        }
    }
}

size_t nezu_encode_frame(uint8_t *out, size_t out_cap, uint8_t msg_type, uint8_t seq,
                         const uint8_t *payload, uint16_t payload_len)
{
    size_t total = NEZU_FRAME_OVERHEAD + payload_len;
    if (total > out_cap || payload_len > NEZU_MAX_PAYLOAD) {
        return 0;
    }
    out[0] = NEZU_MAGIC_0;
    out[1] = NEZU_MAGIC_1;
    out[2] = msg_type;
    out[3] = seq;
    out[4] = (uint8_t)(payload_len & 0xFF);
    out[5] = (uint8_t)(payload_len >> 8);
    if (payload_len > 0 && payload) {
        memcpy(out + 6, payload, payload_len);
    }
    uint16_t crc = nezu_crc16_ccitt(out + 2, 4 + payload_len);
    out[6 + payload_len] = (uint8_t)(crc & 0xFF);
    out[7 + payload_len] = (uint8_t)(crc >> 8);
    return total;
}
