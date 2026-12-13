# nezu

60 FPS **Liquid Glass** desktop companion for the **Waveshare ESP32-S3-Touch-AMOLED-2.16** (`480×480` AMOLED, `CO5300` QSPI, `CST9220` touch, `AXP2101` PMU, `ES8311` speaker + `ES7210` dual-mic array).

## Architecture

- **`firmware/`** — C / ESP-IDF v5.5 + LVGL 9 firmware engineered for maximum responsiveness:
  - Internal DMA SRAM double-buffered display flushes (Core 1) + pre-rendered `480×480` PSRAM Liquid Glass refractive backdrop (zero runtime Gaussian blur) + lock-free spinlock mailbox + table-driven CRC-16.
  - **Left/right swipe carousel** with 4 edge-to-edge Liquid Glass screens and minimal pagination pills:
    1. **Audio & PC Deck** — Now Playing card, `<0.4ms` custom-drawn 16-band glowing spectrum visualizer, Prev / Play-Pause / Next / Mute, linked PC Volume `−`/slider/`+`, and quick `Display Off` button.
    2. **Notifications Overlay** — Live Linux desktop notifications (`org.freedesktop.Notifications`), unread count badge, tap-to-dismiss, Clear All.
    3. **AI Studio** — Switch between **Claude Code**, **Codex**, and **Antigravity**; browse & select **existing conversations** on your PC; dictate **long voice prompts** (up to 2 min) with local `faster-whisper` transcription, scrollable 16 KB PSRAM conversation reader, and toggleable Voice Mode TTS playback.
    4. **PC Controls, Settings & Power** — Linked PC `Screens Off` / `Wake PC` / `Lock PC`, `CO5300` AMOLED brightness slider, `ES8311` speaker volume slider, live `AXP2101` battery/voltage/charging telemetry, Wi-Fi toggle, Dim OLED, and Reboot.
- **`host/`** — Pure-Rust companion daemon (`nezu-daemon`, zero async bloat, precomputed Goertzel FFT LUTs, zero clock subprocesses) with USB-C primary link + Wi-Fi TCP listener (`0.0.0.0:7842`).
- **`scripts/`** — Build, verified 256 KB chunked flash, and local `faster-whisper` STT (`nezu-stt.py`).
- **`protocol/`** — Shared binary CRC-16 wire protocol (`PROTOCOL.md`).
- **`backups/`** — Stock firmware backup manifest, partition table, and restore instructions.

## Quick Start

```bash
# Build & flash ESP32-S3 firmware
./scripts/build-firmware.sh
./scripts/flash-firmware.sh /dev/ttyACM1

# Build & run Rust host daemon
cargo build --release --manifest-path host/Cargo.toml
./host/target/release/nezu-daemon
```
