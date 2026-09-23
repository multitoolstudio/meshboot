#!/usr/bin/env bash
# Build the MeshBoot bootloader.
#
# Needs ESP-IDF 5.x set up in this shell:
#   . $HOME/esp/esp-idf/export.sh
#   ./build.sh
#
# Output: ./bootloader.bin  (flash at 0x0; update.sh bootstrap does this)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
: "${IDF_PATH:?Run '. <esp-idf>/export.sh' first}"

example="$IDF_PATH/examples/custom_bootloader/bootloader_override"
[ -d "$example" ] || { echo "Can't find $example (ESP-IDF 5.x required)"; exit 1; }

work="$here/work"
rm -rf "$work"
cp -r "$example" "$work"
python3 "$here/patch_bootloader.py" "$work"
cp "$here/sdkconfig.defaults" "$work/sdkconfig.defaults"

cd "$work"
${IDF_PY:-idf.py} set-target esp32s3
${IDF_PY:-idf.py} bootloader
cp build/bootloader/bootloader.bin "$here/bootloader.bin"
echo
echo "Built $here/bootloader.bin"
