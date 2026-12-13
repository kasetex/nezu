#!/usr/bin/env bash
set -euo pipefail
export IDF_PATH="/home/kasey/esp/esp-idf"
export ESP_IDF_VERSION="5.5.0"
export IDF_PYTHON_ENV_PATH="/home/kasey/.espressif/python_env/idf5.4_py3.12_env"
touch /home/kasey/.espressif/espidf.constraints.v5.5.txt
echo "5.5" > "$IDF_PYTHON_ENV_PATH/idf_version.txt"
export PATH="$IDF_PYTHON_ENV_PATH/bin:$IDF_PATH/tools:$PATH"
for d in /home/kasey/.espressif/tools/*/*/bin /home/kasey/.espressif/tools/*/*/*/bin; do
    [ -d "$d" ] && export PATH="$d:$PATH"
done
cd /home/kasey/Projects/nezu/firmware
[ -d build ] || idf.py set-target esp32s3
idf.py build
