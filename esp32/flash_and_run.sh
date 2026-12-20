#!/bin/bash
# Build and flash the firmware, then start tools/space_led.py.
#
#   ./flash_and_run.sh              find the board's port automatically
#   ./flash_and_run.sh -p PORT      use this port (e.g. /dev/cu.usbmodem1101)
#
# Needs ESP-IDF: either already loaded in this shell (export.sh), or
# installed in $IDF_PATH or ~/esp/esp-idf.

set -e
cd "$(dirname "$0")"

port_args=()
if [ "$1" = "-p" ] && [ -n "$2" ]; then
    port_args=(-p "$2")
elif [ -n "$1" ]; then
    echo "usage: $0 [-p PORT]" >&2
    exit 2
fi

# Load ESP-IDF if this shell hasn't already.
if ! command -v idf.py >/dev/null 2>&1; then
    idf_export="${IDF_PATH:-$HOME/esp/esp-idf}/export.sh"
    if [ ! -f "$idf_export" ]; then
        echo "ESP-IDF not found at $idf_export." >&2
        echo "Install it (see README.md) or set IDF_PATH." >&2
        exit 1
    fi
    echo "Loading ESP-IDF from $idf_export"
    . "$idf_export" >/dev/null
fi

if [ ! -f sdkconfig ]; then
    echo "No chip chosen yet. Run this once, with your chip:" >&2
    echo "  idf.py set-target esp32s3      # or esp32, esp32c3" >&2
    exit 1
fi

# Flashing ends with a reset that starts the app.
idf.py "${port_args[@]}" build flash

# The board's USB port drops out briefly while it resets.
sleep 2

# ESP-IDF's Python already has pyserial.
python="${IDF_PYTHON_ENV_PATH:+$IDF_PYTHON_ENV_PATH/bin/python}"
exec "${python:-python3}" tools/space_led.py "${port_args[@]}"
