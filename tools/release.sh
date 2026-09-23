#!/usr/bin/env bash
# Builds the files for a GitHub release into release/<version>/:
#
#   bootloader.bin, firmware.bin, layouts/*.bin   what update.sh writes
#   boards/*.json                                 board descriptors
#   meshboot-<board>-<layout>.bin                 one merged image per board,
#                                                 ready to write at 0x0
#   manifest.json                                 what the web flasher reads
#   SHA256SUMS                                    checksums for everything
#   meshboot-<version>-src.zip                    source, from the git tag
#
# Uses the prebuilt launcher in launcher/prebuilt unless --build is given.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cd "$ROOT"

VERSION="$(sed -n 's/.*MESHBOOT_VERSION "\([^"]*\)".*/\1/p' launcher/src/config.h)"
OUT="release/$VERSION"
ESPTOOL="${ESPTOOL:-esptool}"
command -v "$ESPTOOL" >/dev/null || ESPTOOL="python3 -m esptool"

if [ "${1:-}" = --build ]; then
  ( cd launcher && pio run -e esp32s3 )
  cp launcher/.pio/build/esp32s3/firmware.bin launcher/prebuilt/esp32s3/
  cp launcher/.pio/build/esp32s3/layouts/*.bin launcher/prebuilt/esp32s3/layouts/
  ( cd launcher/prebuilt && find esp32s3 -name '*.bin' | sort | xargs sha256sum > SHA256SUMS )
fi

( cd launcher/prebuilt && sha256sum -c --quiet SHA256SUMS ) ||
  { echo "prebuilt files don't match SHA256SUMS; rebuild with --build" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/layouts" "$OUT/boards"
cp bootloader/bootloader.bin "$OUT/"
cp launcher/prebuilt/esp32s3/firmware.bin "$OUT/"
cp launcher/prebuilt/esp32s3/layouts/*.bin "$OUT/layouts/"
cp boards/*.json "$OUT/boards/"

# One merged image per board: bootloader, partition table, launcher and that
# board's descriptor, at the offsets update.sh writes them to.
for bj in boards/*.json; do
  board="$(basename "$bj" .json)"
  layout="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["layout"])' "$bj")"
  csv="launcher/partitions/partitions_$layout.csv"
  factory=$(python3 - "$csv" <<'EOF'
import csv, sys
for r in csv.reader(open(sys.argv[1])):
    if r and not r[0].lstrip().startswith("#") and r[0].strip() == "factory":
        print(f"{int(r[3],0)} {int(r[4],0)}")
EOF
)
  off="${factory%% *}"; size="${factory##* }"
  desc=$(( off + size - 0x1000 ))
  python3 tools/meshboot_inspect.py --board-blob "$bj" "$OUT/.board.bin"
  $ESPTOOL --chip esp32s3 merge-bin --flash-mode dio --flash-freq 80m --flash-size 16MB \
    -o "$OUT/meshboot-$board-$layout.bin" \
    0x0 bootloader/bootloader.bin \
    0x8000 "$OUT/layouts/$layout.bin" \
    "$off" "$OUT/firmware.bin" \
    "$desc" "$OUT/.board.bin" >/dev/null
  rm -f "$OUT/.board.bin"
done

# Manifest for the web flasher: what to write, where, and what it should hash to.
python3 - "$OUT" "$VERSION" <<'EOF'
import csv, hashlib, json, os, sys

out, version = sys.argv[1], sys.argv[2]
sha = lambda p: hashlib.sha256(open(p, "rb").read()).hexdigest()


def factory(layout):
    path = f"launcher/partitions/partitions_{layout}.csv"
    for r in csv.reader(open(path)):
        if r and not r[0].lstrip().startswith("#") and r[0].strip() == "factory":
            return int(r[3], 0), int(r[4], 0)


boards = []
for name in sorted(os.listdir(f"{out}/boards")):
    b = json.load(open(f"{out}/boards/{name}"))
    boards.append({"id": name[:-5], "name": b["name"], "layout": b["layout"],
                   "psram": b.get("psram", "any"), "headless": "display" not in b,
                   "merged": f"meshboot-{name[:-5]}-{b['layout']}.bin"})

layouts = {}
for f in sorted(os.listdir(f"{out}/layouts")):
    layout = f[:-4]
    off, size = factory(layout)
    layouts[layout] = {"table": f"layouts/{f}", "table_offset": 32768,
                       "factory_offset": off, "factory_size": size,
                       "descriptor_offset": off + size - 4096,
                       "sha256": sha(f"{out}/layouts/{f}")}

json.dump({
    "version": version,
    "chip": "esp32s3",
    "flash": {"size": "16MB", "mode": "dio", "freq": "80m"},
    "bootloader": {"file": "bootloader.bin", "offset": 0, "sha256": sha(f"{out}/bootloader.bin")},
    "launcher": {"file": "firmware.bin", "sha256": sha(f"{out}/firmware.bin")},
    "layouts": layouts,
    "boards": boards,
}, open(f"{out}/manifest.json", "w"), indent=2)
EOF

if git rev-parse "v$VERSION" >/dev/null 2>&1; then
  git archive --format=zip --prefix="meshboot-$VERSION/" -o "$OUT/meshboot-$VERSION-src.zip" "v$VERSION"
else
  echo "no tag v$VERSION, skipping the source zip" >&2
fi

( cd "$OUT" && find . -type f ! -name SHA256SUMS | sort | xargs sha256sum > SHA256SUMS )
echo
echo "release/$VERSION:"
ls -lh "$OUT" | tail -n +2
