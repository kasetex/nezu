# Stock Firmware Backup — Waveshare ESP32-S3-Touch-AMOLED-2.16

## Device Information
- **Board:** Waveshare `ESP32-S3-Touch-AMOLED-2.16`
- **Chip:** ESP32-S3 (QFN56, rev v0.2), 240 MHz dual-core LX7
- **Memory:** 16 MB Quad Flash (`0x20:0x4018`), 8 MB OPI PSRAM
- **MAC:** `44:bd:8d:79:26:18`

## Saved Files
- `stock-header-64k.bin` — Direct dump of `0x00000000`–`0x00010000` (bootloader, partition table, NVS, otadata, phy_init) read from `/dev/ttyACM1`.
  - SHA-256: `edd8aa4c270ef02b01967f7789ca53f401f62a44e97b8e8c25185389f6cc5891`
- `ESP32-S3-Touch-AMOLED-2.16_FactoryOnly_20260318.bin` — Official Waveshare factory recovery image matching the device's pre-installed bootloader and partition table (`0x0`–`0x00f20000`).
  - SHA-256: `b6c403e95c6e53eb5417f3e23a0be2e6266734896962bbba1b9906ff1b67762b`
- `ESP32-S3-Touch-AMOLED-2.16_FactoryOnly_20261030.bin` — Latest official Waveshare factory recovery image (16 MB).
  - SHA-256: `9cde9793955cb26dcc1d92c83b3090afc5f15f75ee8dcd077e2d0ecd481cd5ac`

## Partition Table (Stock)
| Name | Type | Subtype | Offset | Size |
| --- | --- | --- | --- | --- |
| `nvs` | `0x01` | `0x02` | `0x00009000` | 24 KB |
| `otadata` | `0x01` | `0x00` | `0x0000f000` | 8 KB |
| `phy_init` | `0x01` | `0x01` | `0x00011000` | 4 KB |
| `factory` | `0x00` | `0x00` | `0x00020000` | 6.00 MB |
| `ota_0` | `0x00` | `0x10` | `0x00620000` | 3.00 MB |
| `assets` | `0x01` | `0x82` | `0x00920000` | 3.00 MB |
| `storage` | `0x01` | `0x82` | `0x00c20000` | 3.00 MB |

## Restore Instructions
```bash
uvx --from esptool esptool --chip esp32s3 --port /dev/ttyACM1 erase-flash
uvx --from esptool esptool --chip esp32s3 --port /dev/ttyACM1 write-flash 0x0 backups/ESP32-S3-Touch-AMOLED-2.16_FactoryOnly_20260318.bin
```
