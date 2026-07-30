#!/bin/sh
# Copyright (C) 2026 Justin Hayes <justinh@rahb.ca>
# Distributed under the terms of the GNU GPLv3 license.

set -eu

profile="${1:-dev}"
target="${2:-esp32c3}"
case "$profile" in
    dev|panda|bentobox|espnow-coordinator|espnow-node|espnow-bridge|espnow-remote) ;;
    *)
        echo "usage: $0 [dev|panda|bentobox|espnow-coordinator|espnow-node|espnow-bridge|espnow-remote] [esp32|esp32c3|esp32s3]" >&2
        exit 2
        ;;
esac

case "$target" in
    esp32|esp32c3|esp32s3) ;;
    *)
        echo "usage: $0 [dev|panda|bentobox|espnow-coordinator|espnow-node|espnow-bridge|espnow-remote] [esp32|esp32c3|esp32s3]" >&2
        exit 2
        ;;
esac

case "$profile:$target" in
    panda:esp32c3|bentobox:esp32c3|espnow-node:esp32c3|espnow-remote:esp32c3|espnow-coordinator:esp32s3|espnow-bridge:esp32s3)
        ;;
    panda:*|bentobox:*)
        echo "$profile is an ESP32-C3 product profile" >&2
        exit 2
        ;;
    espnow-node:*|espnow-remote:*|espnow-coordinator:*|espnow-bridge:*)
        echo "use ESP-NOW nodes/remotes with esp32c3 and coordinators/bridges with esp32s3" >&2
        exit 2
        ;;
esac

if ! command -v idf.py >/dev/null 2>&1; then
    echo "idf.py is not on PATH; source the ESP-IDF export script first" >&2
    exit 1
fi

build_dir="build-${target}-${profile}"
sdkconfig="sdkconfig.${target}.${profile}"
# Apply the chip target last so transport constraints can override a portable
# profile. In particular, the original ESP32 must use UART because it has no
# native USB Serial/JTAG peripheral.
defaults="sdkconfig.defaults;profiles/${profile}.defaults;targets/${target}.defaults"
project_name="klipper_${target}"

# Pass one compiles the MCU objects and generates Klipper's dictionary source.
IDF_TARGET="$target" SDKCONFIG_DEFAULTS="$defaults" idf.py -B "$build_dir" \
    -DSDKCONFIG="$sdkconfig" build

# Pass two compiles that generated source into the final firmware image.
IDF_TARGET="$target" SDKCONFIG_DEFAULTS="$defaults" idf.py -B "$build_dir" \
    -DSDKCONFIG="$sdkconfig" build

python3 ./tools/validate_build.py --profile "$profile" --target "$target" \
    "$build_dir/esp-idf/klipper/klipper.dict"

echo "firmware: $build_dir/${project_name}.bin"
echo "dictionary: $build_dir/esp-idf/klipper/klipper.dict"
