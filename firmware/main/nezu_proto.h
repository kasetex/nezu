#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NEZU_MAGIC_0            0xAA
#define NEZU_MAGIC_1            0x55
#define NEZU_MAX_PAYLOAD        4096
#define NEZU_FRAME_OVERHEAD     8

/* Host -> Device */
#define NEZU_MSG_PING           0x01
#define NEZU_MSG_AUDIO_META     0x10
#define NEZU_MSG_AUDIO_SPECTRUM 0x11
#define NEZU_MSG_ART_CHUNK      0x12
#define NEZU_MSG_ART_CLEAR      0x13
#define NEZU_MSG_NOTIF_PUSH     0x20
#define NEZU_MSG_NOTIF_DISMISS  0x21
#define NEZU_MSG_AI_STATE       0x30
#define NEZU_MSG_VOICE_PCM_DOWN 0x31
#define NEZU_MSG_CONV_LIST_RESP 0x33
#define NEZU_MSG_AI_STREAM      0x34

/* Device -> Host */
#define NEZU_MSG_PONG           0x81
#define NEZU_MSG_MEDIA_CMD      0x90
#define NEZU_MSG_PC_CMD         0x91
#define NEZU_MSG_NOTIF_ACK      0xA0
#define NEZU_MSG_VOICE_CTRL     0xB0
#define NEZU_MSG_VOICE_PCM_UP   0xB1
#define NEZU_MSG_CONV_LIST_REQ  0xB3

typedef void (*nezu_frame_cb_t)(uint8_t msg_type, uint8_t seq, const uint8_t *payload, uint16_t len);

typedef struct {
    uint8_t state;
    uint8_t msg_type;
    uint8_t seq;
    uint16_t expected_len;
    uint16_t pos;
    uint16_t running_crc;
    uint8_t crc_lo;
    uint8_t buf[NEZU_MAX_PAYLOAD + 1];
    nezu_frame_cb_t on_frame;
} nezu_parser_t;

uint16_t nezu_crc16_ccitt(const uint8_t *data, size_t len);
void nezu_parser_init(nezu_parser_t *p, nezu_frame_cb_t cb);
void nezu_parser_feed(nezu_parser_t *p, const uint8_t *data, size_t len);
size_t nezu_encode_frame(uint8_t *out, size_t out_cap, uint8_t msg_type, uint8_t seq,
                         const uint8_t *payload, uint16_t payload_len);

#ifdef __cplusplus
}
#endif
