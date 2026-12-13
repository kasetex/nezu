# Nezu Wire Protocol (v1)

Shared low-latency framed binary protocol used over **USB-Serial/JTAG** (primary) and **TCP over Wi-Fi** (optional fallback).

## Frame Layout

```
+--------+--------+------+-----+--------+--------+-----------+--------+--------+
|  0xAA  |  0x55  | Type | Seq | Len Lo | Len Hi | Payload   | CRC Lo | CRC Hi |
+--------+--------+------+-----+--------+--------+-----------+--------+--------+
  byte 0   byte 1    2      3       4       5      6..6+N-1    6+N      7+N
```

- **Magic:** `0xAA 0x55` (allows clean resync even if boot logs appear on USB-Serial/JTAG).
- **Type:** 1-byte message ID.
- **Seq:** 1-byte rolling sequence counter.
- **Len:** 16-bit little-endian payload length (`0..=2048`).
- **CRC16:** CRC-16/CCITT-FALSE (`poly=0x1021`, `init=0xFFFF`) computed over `[Type, Seq, LenLo, LenHi, Payload...]`.

## Message IDs

### Host -> Device (`0x01..=0x3F`)
| ID | Name | Payload |
| --- | --- | --- |
| `0x01` | `MSG_PING` | JSON `{"time":"23:45"}` |
| `0x10` | `MSG_AUDIO_META` | JSON `{"title":"...","artist":"...","app":"...","playing":true,"vol":65,"muted":false}` |
| `0x11` | `MSG_AUDIO_SPECTRUM` | Raw 16 bytes (`uint8_t[16]`, values `0..=255`) |
| `0x20` | `MSG_NOTIF_PUSH` | JSON `{"id":1,"app":"Discord","title":"...","body":"...","time":"23:41","urgency":1}` |
| `0x21` | `MSG_NOTIF_DISMISS` | JSON `{"id":1}` (`0` clears all) |
| `0x30` | `MSG_AI_STATE` | JSON `{"assistant":"claude","state":"idle\|listening\|thinking\|speaking\|error","transcript":"...","reply":"..."}` |
| `0x31` | `MSG_VOICE_PCM_DOWN` | Raw 16 kHz, 16-bit signed LE mono PCM chunk (up to 640 bytes / 20 ms) |
| `0x32` | `MSG_TASKS_LIST` | JSON `{"tasks":[{"id":"...","label":"..."}]}` |

### Device -> Host (`0x80..=0xBF`)
| ID | Name | Payload |
| --- | --- | --- |
| `0x81` | `MSG_PONG` | JSON `{"bat":87,"mv":4092,"chg":1,"vbus":1,"bright":80,"vol":70,"wifi":0}` |
| `0x90` | `MSG_MEDIA_CMD` | JSON `{"cmd":"play_pause\|next\|prev\|vol\|mute","val":65}` |
| `0xA0` | `MSG_NOTIF_ACK` | JSON `{"id":1,"action":"dismiss\|clear_all"}` |
| `0xB0` | `MSG_VOICE_CTRL` | JSON `{"cmd":"start\|stop\|cancel","assistant":"claude\|codex\|antigravity\|desktop"}` |
| `0xB1` | `MSG_VOICE_PCM_UP` | Raw 16 kHz, 16-bit signed LE mono PCM chunk (640 bytes / 20 ms) |
| `0xB2` | `MSG_TASK_RUN` | JSON `{"id":"...","assistant":"claude\|codex\|antigravity\|desktop"}` |
