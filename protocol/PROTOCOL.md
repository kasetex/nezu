# Nezu Wire Protocol (v2)

High-speed CRC-16 binary framed protocol used identically over **USB-Serial/JTAG** (primary) and **TCP over Wi-Fi** (optional fallback).

## Frame Layout

```
+--------+--------+------+-----+--------+--------+-----------+--------+--------+
|  0xAA  |  0x55  | Type | Seq | Len Lo | Len Hi | Payload   | CRC Lo | CRC Hi |
+--------+--------+------+-----+--------+--------+-----------+--------+--------+
```

- **Max Payload:** `4096` bytes
- **CRC16:** CRC-16/CCITT-FALSE (`poly=0x1021`, `init=0xFFFF`) over `[Type, Seq, LenLo, LenHi, Payload...]`

## Message IDs

### Host -> Device (`0x01..=0x3F`)
| ID | Name | Payload |
| --- | --- | --- |
| `0x01` | `MSG_PING` | JSON `{"time":"00:15","date":"Sunday, December 13"}` |
| `0x10` | `MSG_AUDIO_META` | JSON `{"has_media":true,"title":"...","artist":"...","album":"...","app":"...","playing":true,"pos_s":62,"len_s":243,"vol":65,"muted":false}` |
| `0x11` | `MSG_AUDIO_SPECTRUM` | Raw 16 bytes (`uint8_t[16]`, values `0..=255`) |
| `0x12` | `MSG_ART_CHUNK` | Raw binary: `uint16_t gen_le`, `uint16_t offset_px_le`, `uint16_t count_px_le`, + `count_px` LE RGB565 pixels (`160x160`) |
| `0x13` | `MSG_ART_CLEAR` | Empty payload — clears album art & restores default ambient gradient |
| `0x20` | `MSG_NOTIF_PUSH` | JSON `{"id":1,"app":"Discord","title":"...","body":"...","time":"00:15","urgency":1}` |
| `0x21` | `MSG_NOTIF_DISMISS` | JSON `{"id":1}` (`0` clears all) |
| `0x30` | `MSG_AI_STATE` | JSON `{"assistant":"claude","state":"idle\|listening\|thinking\|speaking\|error","transcript":"...","reply":"..."}` |
| `0x31` | `MSG_VOICE_PCM_DOWN` | Raw 16 kHz, 16-bit signed LE mono PCM chunk |
| `0x33` | `MSG_CONV_LIST_RESP` | JSON `{"provider":"claude","convs":[{"id":"","title":"+ New Chat","age":""},...]}` |
| `0x34` | `MSG_AI_STREAM` | JSON `{"assistant":"claude","state":"thinking\|speaking\|idle\|error","append":true,"text":"..."}` |

### Device -> Host (`0x80..=0xBF`)
| ID | Name | Payload |
| --- | --- | --- |
| `0x81` | `MSG_PONG` | JSON `{"bat":87,"mv":4092,"chg":1,"vbus":1,"bright":80,"vol":70,"wifi":0}` |
| `0x90` | `MSG_MEDIA_CMD` | JSON `{"cmd":"play_pause\|next\|prev\|vol\|vol_step\|mute","val":65}` |
| `0x91` | `MSG_PC_CMD` | JSON `{"cmd":"screen_off\|screen_wake\|lock\|mute"}` |
| `0xA0` | `MSG_NOTIF_ACK` | JSON `{"id":1,"action":"dismiss\|clear_all"}` |
| `0xB0` | `MSG_VOICE_CTRL` | JSON `{"cmd":"start\|stop\|cancel","assistant":"claude\|codex\|antigravity","conv_id":"...","voice_mode":true}` |
| `0xB1` | `MSG_VOICE_PCM_UP` | Raw 16 kHz, 16-bit signed LE mono PCM chunk (640 bytes / 20 ms) |
| `0xB3` | `MSG_CONV_LIST_REQ` | JSON `{"provider":"claude\|codex\|antigravity"}` |
