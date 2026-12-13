# nezu

60 FPS **Liquid Glass** desktop companion for the **Waveshare ESP32-S3-Touch-AMOLED-2.16** (`480×480` AMOLED, `CO5300` QSPI, `CST9220` touch, `AXP2101` PMU, `ES8311` speaker + `ES7210` dual-mic array).

## Architecture

- **`firmware/`** — C / ESP-IDF v5.5 + LVGL 9 firmware engineered for maximum responsiveness:
  - Internal DMA SRAM double-buffered display flushes (Core 1) + **dynamic album-art-driven blurred ambient backdrop** (Core 0 3-pass separable box blur of live `160×160` RGB565 cover art, reverting to the dreamy purple/cobalt/magenta/teal mesh when nothing is playing) + frosted neutral-white translucent glass cards + clean top-right glyph & sun bar + lock-free spinlock mailbox + table-driven CRC-16.
  - **2D Swipe Carousel** — **Left/Right** switches between 4 main contexts; **Up/Down** reveals spacious sub-screens inside each context (large touch targets, zero clutter):
    1. **Audio** — `(0,0)` Now Playing (live `160×160` album cover, track/artist/album, live progress bar, large Prev / solid-white Play-Pause / Next) or calm Nothing Playing clock & date; swipe down to `(0,1)` for 16-band spectrum visualizer, large PC Volume slider, and Mute PC.
    2. **Notifications** — `(1,0)` Top 3 frosted Linux desktop notification cards (`org.freedesktop.Notifications`) + Clear All; swipe down to `(1,1)` for full scrollable inbox (tap to dismiss).
    3. **AI Studio** — `(2,0)` Giant tap-to-speak Voice Orb + live preview; swipe down to `(2,1)` for **Claude Code** / **Codex** / **Antigravity** provider picker + existing conversations; swipe down again to `(2,2)` for full-screen scrollable 16 KB PSRAM transcript reader + Voice Mode TTS toggle & Cancel.
    4. **Controls & Settings** — `(3,0)` AMOLED Brightness (`Night` / `Dim` / `Full` presets + slider) & large Linked PC `Screens Off` / `Wake PC` buttons; swipe down to `(3,1)` for live `AXP2101` battery/power telemetry, `ES8311` speaker volume, `Lock PC`, `Wi-Fi`, and `Reboot`.
  - **Contextual Physical Buttons** (top edge, left to right when facing screen):
    - **`BOOT` (`GPIO0`)**: Contextual primary action — Audio (short: Play/Pause, double: Next, long: Mute PC), Notifications (short: Dismiss top, long: Clear all), AI Studio (short: Start/Stop Voice, double: Cycle Provider, long: Cancel), Controls (short: Toggle PC Screens Off/On, double: Cycle Brightness, long: Lock PC).
    - **`PWR` (`AXP2101`)**: Short press toggles AMOLED sleep/wake (any button wakes); long press powers off (on battery) or reboots (on USB).
    - **`IO18` (`GPIO18`)**: Short press cycles main screens; double press cycles vertical sub-screens; long press jumps straight to AI Voice and starts listening from any screen.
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
