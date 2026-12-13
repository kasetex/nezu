# nezu

Liquid Glass desktop companion for the **Waveshare ESP32-S3-Touch-AMOLED-2.16** (`480x480` rounded AMOLED, `CO5300` QSPI, `CST9220` touch, `AXP2101` PMU, `ES8311` speaker, `ES7210` dual-mic array).

Built in C (ESP-IDF v5.5 + LVGL 9) on the device and Rust on the Linux host, connected over USB-C (with a Wi-Fi TCP fallback). Inspired by [esp32-glass-ui](https://github.com/kasetex/esp32-glass-ui).

| now playing | nothing playing | spectrum & volume |
| :---: | :---: | :---: |
| <img src="docs/screenshots/now_playing.png" width="240" alt="Now Playing screen" /> | <img src="docs/screenshots/nothing_playing.png" width="240" alt="Nothing Playing clock screen" /> | <img src="docs/screenshots/spectrum_volume.png" width="240" alt="Spectrum and PC volume screen" /> |
| **notifications** | **ai voice** | **controls** |
| <img src="docs/screenshots/notifications.png" width="240" alt="Notifications screen" /> | <img src="docs/screenshots/ai_voice.png" width="240" alt="AI Voice screen" /> | <img src="docs/screenshots/controls.png" width="240" alt="Display and PC controls screen" /> |

## Features

- **Dynamic album-art backdrop** — Streams `160x160` RGB565 cover art from MPRIS and runs a 3-pass separable blur on Core 0 to tint the background behind frosted glass cards. Falls back to a calm purple/cobalt/magenta/teal gradient mesh when nothing is playing.
- **2D swipe navigation** — Swipe **left/right** between 4 main contexts, and **up/down** for deeper controls in each one:
  1. **Audio** — `(0,0)` Now Playing with cover art, live progress, and transport controls (or clock & date when idle); swipe down to `(0,1)` for a 16-band PipeWire spectrum, PC volume slider, and mute.
  2. **Notifications** — `(1,0)` Top 3 Linux desktop notifications (`org.freedesktop.Notifications`) + Clear; swipe down to `(1,1)` for the full scrollable inbox.
  3. **AI Studio** — `(2,0)` Tap-to-speak waveform orb + live preview; swipe down to `(2,1)` to switch between **Claude Code**, **Codex**, and **Antigravity** and pick existing conversations; swipe down to `(2,2)` for the full scrollable transcript reader and TTS voice toggle.
  4. **Controls & Settings** — `(3,0)` AMOLED brightness (`Night` / `Dim` / `Full` + slider) and Linked PC `Screens Off` / `Wake PC`; swipe down to `(3,1)` for `AXP2101` battery/power telemetry, speaker volume, `Lock PC`, `Wi-Fi`, and `Reboot`.
- **Contextual physical buttons** (top edge, left to right facing the screen):
  - **`BOOT` (`GPIO0`)** — Primary action for the current screen: Audio (short: Play/Pause, double: Next, long: Mute PC), Notifications (short: Dismiss top, long: Clear all), AI Studio (short: Start/Stop Voice, double: Cycle Provider, long: Cancel), Controls (short: Toggle PC Screens Off/On, double: Cycle Brightness, long: Lock PC).
  - **`PWR` (`AXP2101`)** — Short press sleeps/wakes the AMOLED (any button wakes); long press powers off on battery or reboots on USB.
  - **`IO18` (`GPIO18`)** — Short press cycles main screens; double press cycles vertical sub-screens; long press jumps straight to AI Voice and starts listening from anywhere.
- **Fast on-device rendering** — Internal DMA SRAM double-buffered flushes on Core 1, lock-free mailbox updates, rounded-corner safe-area padding across every screen, and a table-driven CRC-16 binary protocol.

## Repository Layout

- **`firmware/`** — C / ESP-IDF v5.5 + LVGL 9 firmware for the Waveshare ESP32-S3-Touch-AMOLED-2.16.
- **`host/`** — Pure-Rust Linux companion daemon (`nezu-daemon`) with MPRIS media sync, PipeWire spectrum, desktop notification listener, X11 display control, AI CLI bridge, and `systemd --user` unit (`host/nezu.service`).
- **`scripts/`** — Firmware build & chunked flash helpers, album-art RGB565 converter (`nezu-art.py`), and local `faster-whisper` speech-to-text helper (`nezu-stt.py`).
- **`protocol/`** — Shared binary CRC-16 wire protocol specification (`protocol/PROTOCOL.md`).
- **`backups/`** — Stock firmware backup layout and restore instructions.

## Quick Start

### Prerequisites

- **Firmware**: [ESP-IDF v5.5](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/) (`IDF_PATH` set or installed under `~/esp/v5.5/esp-idf`).
- **Host daemon (Linux)**: Rust (`cargo`), `dbus-monitor`, `pactl` / `pw-record` (PipeWire/PulseAudio), `xset` (optional, for PC display sleep/wake), and Python 3 with `Pillow` (for album art) and `faster-whisper` (optional, for local voice transcription).

### Build & Flash Firmware

```bash
./scripts/build-firmware.sh
./scripts/flash-firmware.sh /dev/ttyACM0
```

### Build & Run Host Daemon

```bash
cargo build --release --manifest-path host/Cargo.toml
./host/target/release/nezu-daemon
```

The daemon auto-detects the ESP32-S3 over USB-C and also listens on TCP `0.0.0.0:7842` for Wi-Fi connections.

### Run as a `systemd --user` Service

```bash
mkdir -p ~/.config/systemd/user
cp host/nezu.service ~/.config/systemd/user/nezu.service
# Edit WorkingDirectory / ExecStart if your clone is not at ~/Projects/nezu
systemctl --user daemon-reload
systemctl --user enable --now nezu.service
```

Check logs anytime with:

```bash
journalctl --user -u nezu.service -f
```

## License

[MIT](LICENSE)
