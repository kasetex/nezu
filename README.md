# nezu

Low-latency **Liquid Glass** desktop companion for the **Waveshare ESP32-S3-Touch-AMOLED-2.16** (`480×480` AMOLED, `CO5300` QSPI, `CST9220` touch, `AXP2101` PMU, `ES8311` speaker + `ES7210` dual-mic array).

## Architecture

- **`firmware/`** — C / ESP-IDF v5.4 + LVGL 9 firmware tuned for dual-core 240 MHz ESP32-S3 + 8 MB Octal PSRAM:
  1. **Audio Overlay (`esp32-glassui`)** — Now Playing metadata, 16-band real-time PipeWire spectrum visualizer, transport controls, bidirectional PC volume slider.
  2. **Notifications Overlay** — Live Linux desktop notifications (`org.freedesktop.Notifications`), unread badge, tap-to-dismiss, Clear All.
  3. **Voice AI & Remote Tasks** — Switch between **Claude CLI**, **Codex**, **Antigravity**, and **Claude Desktop**; dual-mic push-to-talk orb + ES8311 TTS playback + 4 one-tap remote task chips.
  4. **Settings & Telemetry** — `CO5300` AMOLED brightness, `ES8311` speaker volume, live `AXP2101` battery %, VBAT/VBUS voltage & charging status, USB-C / Wi-Fi toggle, screen dim & reboot.
- **`host/`** — Native Rust companion daemon (`nezu-daemon`) with USB-C primary transport + optional Wi-Fi TCP fallback (`0.0.0.0:7842`).
- **`protocol/`** — Shared binary CRC-16 framed wire protocol (`PROTOCOL.md`).
- **`backups/`** — Stock firmware backup manifest, partition table, and restore instructions.

## Quick Start

### 1. Build & Flash Firmware (ESP-IDF v5.4+)
```bash
source ~/esp/esp-idf/export.sh
cd firmware
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM1 flash
```

### 2. Build & Run Rust Host Daemon
```bash
cd host
cargo build --release
./target/release/nezu-daemon
```

Configuration (STT, TTS, assistant binaries, remote task presets, Wi-Fi TCP bind) lives at `~/.config/nezu/config.toml` and is auto-created on first run.
