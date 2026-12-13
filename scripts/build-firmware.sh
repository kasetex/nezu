#!/usr/bin/env bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
export IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf}"
export ESP_IDF_VERSION="${ESP_IDF_VERSION:-5.5.0}"
if [ -z "${IDF_PYTHON_ENV_PATH:-}" ]; then
    IDF_PYTHON_ENV_PATH=$(ls -d "$HOME"/.espressif/python_env/idf*_env 2>/dev/null | head -n 1 || true)
    export IDF_PYTHON_ENV_PATH
fi
[ -d "$HOME/.espressif" ] && touch "$HOME/.espressif/espidf.constraints.v5.5.txt"
[ -n "${IDF_PYTHON_ENV_PATH:-}" ] && export PATH="$IDF_PYTHON_ENV_PATH/bin:$PATH"
export PATH="$IDF_PATH/tools:$PATH"
for d in "$HOME"/.espressif/tools/*/*/bin "$HOME"/.espressif/tools/*/*/*/bin; do
    [ -d "$d" ] && export PATH="$d:$PATH"
done
cd "$REPO_DIR/firmware"
[ -d build ] || idf.py set-target esp32s3
idf.py build
