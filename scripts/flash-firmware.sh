#!/usr/bin/env bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${1:-}"
if [ -z "$PORT" ]; then
    PORT=$(ls /dev/serial/by-id/usb-Espressif_* 2>/dev/null | head -n 1 || true)
    [ -z "$PORT" ] && PORT="/dev/ttyACM0"
fi
PY="${ESPTOOL_PYTHON:-$(ls "$HOME"/.espressif/python_env/idf*_env/bin/python 2>/dev/null | head -n 1 || echo python3)}"
BUILD_DIR="$REPO_DIR/firmware/build"
CHUNK_DIR="/tmp/nezu-flash-chunks"
rm -rf "$CHUNK_DIR"
mkdir -p "$CHUNK_DIR"

flash_with_retry() {
    local after="$1"
    shift
    for attempt in 1 2 3 4; do
        if "$PY" -m esptool --chip esp32s3 --port "$PORT" -b 460800 \
            --before default_reset --after "$after" write_flash \
            --flash_mode dio --flash_freq 80m --flash_size 16MB "$@"; then
            return 0
        fi
        echo "  retrying ($attempt/4)..."
        sleep 1
    done
    return 1
}

echo "Flashing bootloader + partition table..."
flash_with_retry no_reset \
    0x0 "$BUILD_DIR/bootloader/bootloader.bin" \
    0x8000 "$BUILD_DIR/partition_table/partition-table.bin"

# 256KB (0x40000) sector-aligned chunks (~1.1s each, reliable over USB-Serial/JTAG)
split -b 262144 -d "$BUILD_DIR/nezu_firmware.bin" "$CHUNK_DIR/chunk_"

OFFSET=$((0x10000))
CHUNKS=("$CHUNK_DIR"/chunk_*)
LAST_IDX=$((${#CHUNKS[@]} - 1))

for i in "${!CHUNKS[@]}"; do
    f="${CHUNKS[$i]}"
    HEX_OFF=$(printf "0x%x" "$OFFSET")
    AFTER="no_reset"
    if [ "$i" -eq "$LAST_IDX" ]; then
        AFTER="hard_reset"
    fi
    sleep 0.4
    echo "Flashing chunk $((i+1))/${#CHUNKS[@]} -> $HEX_OFF..."
    flash_with_retry "$AFTER" "$HEX_OFF" "$f"
    SZ=$(stat -c%s "$f")
    OFFSET=$((OFFSET + SZ))
done

rm -rf "$CHUNK_DIR"
echo "Flash complete!"
