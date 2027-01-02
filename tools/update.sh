#!/usr/bin/env bash
# MeshBoot helper for ESP32-S3 boards with 16 MB flash.
#
# Over USB (esptool; board connected by cable):
#   update.sh bootstrap <board> [--layout L] [--import backup.bin | --no-backup]
#                                       First install. ERASES THE WHOLE CHIP.
#                                       <board>: a file in boards/ (update.sh boards)
#                                       --layout: 4slot, 3slot, tbeam1w or bigdata
#                                       (default: the board's, or with --import the
#                                       one whose data area matches the backup).
#                                       Takes a full backup first unless given one
#                                       (--import) or --no-backup.
#                                       --import carries over the firmware, identity
#                                       and data from a backup of the old install.
#   update.sh launcher                  Update the launcher only. Profiles are kept.
#   update.sh board <board>             Change the board descriptor. Profiles are kept.
#   update.sh boards                    List the known boards.
#   update.sh wifi-password [pw]        Show the Wi-Fi mode password, or set a fixed
#                                       one (8-63 characters). "--random" goes back
#                                       to a new password per session, shown on the
#                                       screen. Profiles are kept.
#   update.sh backup [file]             Save a full 16 MB flash image.
#   update.sh restore <file>            Write a full flash image back.
#   update.sh reset-store               Erase all profiles and saved data (keeps the
#                                       firmware; the launcher re-imports it).
#   update.sh flash-slot <slot> <file>  Advanced: write firmware straight into a slot.
#
# Over Wi-Fi (join the MeshBoot-XXXX hotspot first; device in "Wi-Fi mode"):
#   update.sh list                      Show profiles and firmware slots.
#   update.sh new <file.bin> [name] [--force]
#                                       New profile (fresh identity) from a firmware file.
#   update.sh update <profile> <file.bin> [--force]
#                                       Update a profile's firmware; keeps its data.
#   update.sh rename <profile> <new name>
#   update.sh default <profile>         Start this profile at power-on.
#   update.sh delete <profile>          Delete a profile and its saved data.
#   update.sh start <profile>           Leave Wi-Fi mode and boot this profile.
#   update.sh exit                      Leave Wi-Fi mode.
#
# Anywhere:
#   update.sh inspect <file.bin>...     Check what a firmware file is before using it.
#
# <profile> is a profile name or id. Environment variables:
#   MESHBOOT_PORT  serial port for esptool (default: auto-detect)
#   MESHBOOT_HOST  device address in Wi-Fi mode (default: 192.168.4.1)
#   ESPTOOL        esptool command (default: esptool, esptool.py or python3 -m esptool)

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
HOST="${MESHBOOT_HOST:-192.168.4.1}"
INSPECT="$HERE/meshboot_inspect.py"

die() { echo "error: $*" >&2; exit 1; }
say() { echo "==> $*"; }

# --- esptool ------------------------------------------------------------------

find_esptool() {
  if [ -n "${ESPTOOL:-}" ]; then echo "$ESPTOOL"; return; fi
  if command -v esptool >/dev/null 2>&1; then echo esptool; return; fi
  if command -v esptool.py >/dev/null 2>&1; then echo esptool.py; return; fi
  if python3 -c "import esptool" >/dev/null 2>&1; then echo "python3 -m esptool"; return; fi
  die "esptool not found. Install it with: pip install esptool"
}

# esptool v5 renamed write_flash -> write-flash etc. Use whichever it knows.
esp() {
  local cmd="$1"; shift
  local tool; tool="$(find_esptool)"
  if [ -z "${ESPTOOL_DASHES:-}" ]; then
    if $tool write-flash --help >/dev/null 2>&1; then ESPTOOL_DASHES=1; else ESPTOOL_DASHES=0; fi
  fi
  [ "$ESPTOOL_DASHES" = 1 ] && cmd="${cmd//_/-}"
  local port=()
  [ -n "${MESHBOOT_PORT:-}" ] && port=(--port "$MESHBOOT_PORT")
  $tool --chip esp32s3 ${port[@]+"${port[@]}"} --baud 921600 "$cmd" "$@"
}

# Offset of a partition, read from the layout CSV.
part_offset() {  # csv name
  awk -F, -v n="$2" '!/^#/ { gsub(/[ \t]/, ""); if ($1 == n) { print $4; exit } }' "$1"
}
part_size() {
  awk -F, -v n="$2" '!/^#/ { gsub(/[ \t]/, ""); if ($1 == n) { print $5; exit } }' "$1"
}

LAYOUTS="4slot 3slot tbeam1w bigdata"
BOARDS_DIR="$ROOT/boards"

board_json() {  # board name -> descriptor file (older names are still accepted)
  local b="${1:-}"
  case "$b" in
    heltec-v4-3slot|3slot) b=heltec-v4 ;;
    4slot) b=heltec-v4 ;;
    tbeam1w|t-beam-1w) b=tbeam-1w ;;
  esac
  [ -f "$BOARDS_DIR/$b.json" ] ||
    die "unknown board '$1'. Boards: $(board_list). Any ESP32-S3 board with 16 MB flash
works as esp32s3-generic (headless)."
  echo "$BOARDS_DIR/$b.json"
}
board_list() { (cd "$BOARDS_DIR" && ls *.json | sed 's/\.json$//' | tr '\n' ' '); }
board_field() {  # json key
  python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get(sys.argv[2], ""))' "$1" "$2"
}

layout_csv() {
  case "$1" in 4slot|3slot|tbeam1w|bigdata) ;; *) die "layout must be one of: $LAYOUTS" ;; esac
  echo "$ROOT/launcher/partitions/partitions_$1.csv"
}

# Your own build if there is one, otherwise the prebuilt copy shipped alongside.
build_dir() {
  if [ -f "$ROOT/launcher/.pio/build/esp32s3/firmware.bin" ]; then
    echo "$ROOT/launcher/.pio/build/esp32s3"
  else
    echo "$ROOT/launcher/prebuilt/esp32s3"
  fi
}

# Say which launcher binary is about to be written, and check the prebuilt
# ones against their checksums.
describe_launcher() {
  local dir; dir="$(build_dir)"
  local ver
  ver="$(grep -a -o 'MeshBoot-version=[0-9.]*' "$dir/firmware.bin" | head -1 | cut -d= -f2)" || true
  case "$dir" in
    */prebuilt/*)
      (cd "$ROOT/launcher/prebuilt" && sha256sum -c --quiet SHA256SUMS) ||
        die "the prebuilt launcher files don't match prebuilt/SHA256SUMS" ;;
  esac
  say "Launcher ${ver:-(unknown version)} from ${dir#"$ROOT"/}/firmware.bin"
}

# The chip must be an ESP32-S3 with 16 MB flash, and its PSRAM must be what
# the board descriptor says (octal PSRAM owns pins other boards use).
check_chip() {  # descriptor
  [ -n "${MESHBOOT_SKIP_CHIP_CHECK:-}" ] && return
  local info; info="$(esp flash_id 2>&1)" || die "can't talk to the board:
$info"
  echo "$info" | grep -q "ESP32-S3" || die "this isn't an ESP32-S3 board"
  echo "$info" | grep -q "flash size: 16MB" || die "MeshBoot needs 16 MB of flash"
  local want octal=no; want="$(board_field "$1" psram)"
  echo "$info" | grep -Eq "Embedded PSRAM (8|16)MB" && octal=yes
  case "$want/$octal" in
    octal/no) die "this chip has no octal PSRAM, so it isn't a $(board_field "$1" name).
Pick the right board (or set MESHBOOT_SKIP_CHIP_CHECK=1 if you're sure)." ;;
    quad/yes|none/yes) die "this chip has octal PSRAM, so it isn't a $(board_field "$1" name).
Pick the right board (for a Heltec V4-R8: heltec-v4-r8)." ;;
  esac
}

# The descriptor lives in the last 4 KB of the launcher's partition.
descriptor_offset() {  # csv
  printf '0x%X' $(( $(part_offset "$1" factory) + $(part_size "$1" factory) - 0x1000 ))
}

# Writes the board descriptor for this board into a file ready to flash.
# Boards without a display get a Wi-Fi password, printed here, since the
# device can't show one.
make_descriptor() {  # descriptor-json out
  local pw=""
  if [ -z "$(board_field "$1" display)" ]; then
    pw="$(python3 -c 'import secrets; print("".join(secrets.choice("abcdefghjkmnpqrstuvwxyz23456789") for _ in range(10)))')"
  fi
  python3 "$INSPECT" --board-blob "$1" "$2" $pw >/dev/null || die "bad board descriptor $1"
  [ -n "$pw" ] && say "This board has no display. Its Wi-Fi mode password is: $pw
    (shown again by: $0 wifi-password)"
  return 0
}

need_file() { [ -f "$1" ] || die "missing $1
  $2"; }

confirm() {
  local answer
  read -r -p "$1 Type YES to continue: " answer
  [ "$answer" = "YES" ] || die "cancelled"
}

# Which layout is on the device? Compare its partition table with the builds.
device_layout() {
  local tmp; tmp="$(mktemp)"
  esp read_flash 0x8000 0xC00 "$tmp" >/dev/null
  for l in $LAYOUTS; do
    local pb; pb="$(build_dir)/layouts/$l.bin"
    if [ -f "$pb" ] && cmp -s -n "$(wc -c <"$pb")" "$tmp" "$pb"; then
      rm -f "$tmp"; echo "$l"; return
    fi
  done
  rm -f "$tmp"; echo unknown
}

cmd_bootstrap() {
  [ $# -ge 1 ] || die "usage: $0 bootstrap <board> [--layout L] [--import backup.bin | --no-backup]
  boards: $(board_list)"
  local bj; bj="$(board_json "$1")"
  local layout; layout="$(board_field "$bj" layout)"
  [ "$1" = heltec-v4-3slot ] || [ "$1" = 3slot ] && layout=3slot
  shift
  local import="" backup=1 picked=""
  while [ $# -gt 0 ]; do
    case "$1" in
      --import)
        import="${2:-}"; shift
        [ -f "$import" ] || die "--import needs a backup file (make one with: $0 backup)" ;;
      --no-backup) backup=0 ;;
      --layout) layout="${2:-}"; picked=1; shift ;;
      *) die "unknown option $1" ;;
    esac
    shift
  done
  local csv; csv="$(layout_csv "$layout")"
  local dir; dir="$(build_dir)"
  local bl="$ROOT/bootloader/bootloader.bin"
  local pt="$dir/layouts/$layout.bin"
  local app="$dir/firmware.bin"
  need_file "$bl" "Build it first: cd bootloader && ./build.sh"
  need_file "$pt" "Build the launcher first: cd launcher && pio run"
  need_file "$app" "Build the launcher first: cd launcher && pio run"
  local factory; factory="$(part_offset "$csv" factory)"
  local button; button="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["button"]["name"] if json.load(open(sys.argv[1]))["button"]["pin"] == 0 else "BOOT")' "$bj")"
  local tmp; tmp="$(mktemp -d)"
  local extra=()

  if [ -n "$import" ]; then
    say "Reading $import"
    local out
    out="$(python3 "$INSPECT" --split-backup "$import" "$tmp")" || die "can't import that backup"
    echo "$out" | sed '$d'
    local sizes nvs_sz fs_sz want_nvs want_fs slot_sz
    sizes="$(echo "$out" | tail -1)"
    nvs_sz="${sizes#nvs=}"; nvs_sz="${nvs_sz%% *}"
    fs_sz="${sizes##*spiffs=}"
    if [ -z "$picked" ]; then
      # The data is copied as it is, so the data areas must be the same size.
      # Use the board's own layout if it fits, else the first one that does.
      local l c
      for l in "$layout" $LAYOUTS; do
        c="$(layout_csv "$l")"
        if [ "$nvs_sz" -eq $(( $(part_size "$c" nvs) )) ] && [ "$fs_sz" -eq $(( $(part_size "$c" spiffs) )) ]; then
          layout="$l"; csv="$c"; pt="$dir/layouts/$l.bin"
          break
        fi
      done
      need_file "$pt" "Build the launcher first: cd launcher && pio run"
      factory="$(part_offset "$csv" factory)"
    fi
    want_nvs=$(( $(part_size "$csv" nvs) ))
    want_fs=$(( $(part_size "$csv" spiffs) ))
    slot_sz=$(( $(part_size "$csv" slot0) ))
    if [ "$nvs_sz" -ne "$want_nvs" ] || [ "$fs_sz" -ne "$want_fs" ]; then
      die "the backup's data partitions (nvs $nvs_sz, spiffs $fs_sz bytes) don't match the
$layout layout (nvs $want_nvs, spiffs $want_fs), so they can't be copied across as-is.
Leave out --layout to let this pick one that matches, or keep the backup and move your
settings with the firmware's own export (meshtastic --export-config / --configure)."
    fi
    [ "$(wc -c <"$tmp/app.bin")" -le "$slot_sz" ] || die "the backup's firmware is larger than a slot"
    extra=("$(part_offset "$csv" slot0)" "$tmp/app.bin"
           "$(part_offset "$csv" nvs)" "$tmp/nvs.bin"
           "$(part_offset "$csv" spiffs)" "$tmp/spiffs.bin")
  fi

  echo
  echo "This installs MeshBoot for a $(board_field "$bj" name) ($layout layout) and ERASES"
  echo "EVERYTHING on the board."
  if [ -n "$import" ]; then
    echo "The firmware, identity and data from $import become your first profile."
  elif [ $backup = 1 ]; then
    echo "A full backup of the board is saved first."
  fi
  echo "(If esptool can't connect: hold $button, tap RST, release $button, and retry.)"
  echo
  describe_launcher
  check_chip "$bj"
  confirm "Erase and install?"
  if [ -z "$import" ] && [ $backup = 1 ]; then cmd_backup; fi
  make_descriptor "$bj" "$tmp/board.bin"
  say "Erasing flash (takes ~30 s)"
  esp erase_flash
  say "Writing bootloader, partition table, launcher and board descriptor${import:+, plus the imported firmware and data}"
  esp write_flash 0x0 "$bl" 0x8000 "$pt" "$factory" "$app" "$(descriptor_offset "$csv")" "$tmp/board.bin" \
    ${extra[@]+"${extra[@]}"}
  rm -rf "$tmp"
  say "Done. Press RST. On first start MeshBoot prepares its storage${import:+ and saves the imported data as a profile}."
}

# Reads the board descriptor on the device into $2 and prints its name ("" if none).
device_board() {  # csv out
  esp read_flash "$(descriptor_offset "$1")" 0x1000 "$2" >/dev/null
  python3 - "$2" <<'EOF'
import json, sys
d = open(sys.argv[1], "rb").read()
if d[:4] == b"MBBD":
    n = int.from_bytes(d[4:8], "little")
    if n <= 4084:
        print(json.loads(d[8:8 + n]).get("name", "?"))
EOF
}

cmd_launcher() {
  local layout; layout="$(device_layout)"
  [ "$layout" = unknown ] && die "the partition table on the device doesn't match any MeshBoot
layout. If the device isn't running MeshBoot yet, use: $0 bootstrap"
  local csv; csv="$(layout_csv "$layout")"
  local app; app="$(build_dir)/firmware.bin"
  need_file "$app" "Build it first: cd launcher && pio run"
  describe_launcher
  local tmp; tmp="$(mktemp -d)"
  local have; have="$(device_board "$csv" "$tmp/cur.bin")"
  local files=("$(part_offset "$csv" factory)" "$app")
  if [ -z "$have" ]; then
    # Launchers before 0.9.6 had the board compiled in: pick the descriptor
    # for the board that layout was installed for.
    local b=tbeam-1w
    if [ "$layout" != tbeam1w ]; then
      b=heltec-v4
      esp flash_id 2>&1 | grep -Eq "Embedded PSRAM (8|16)MB" && b=heltec-v4-r8
    fi
    say "No board descriptor on the device yet; adding the one for $b (change it with: $0 board <board>)"
    make_descriptor "$BOARDS_DIR/$b.json" "$tmp/board.bin"
    files+=("$(descriptor_offset "$csv")" "$tmp/board.bin")
  else
    say "Board: $have"
  fi
  say "Device uses the $layout layout. Writing the launcher (profiles are kept)"
  esp write_flash "${files[@]}"
  rm -rf "$tmp"
  say "Done. Press RST."
}

cmd_board() {
  [ $# -ge 1 ] || die "usage: $0 board <board>   boards: $(board_list)"
  local bj; bj="$(board_json "$1")"
  local layout; layout="$(device_layout)"
  [ "$layout" = unknown ] && die "the device doesn't run MeshBoot; use: $0 bootstrap $1"
  local csv; csv="$(layout_csv "$layout")"
  check_chip "$bj"
  local tmp; tmp="$(mktemp -d)"
  make_descriptor "$bj" "$tmp/board.bin"
  esp write_flash "$(descriptor_offset "$csv")" "$tmp/board.bin"
  rm -rf "$tmp"
  say "Board set to $(board_field "$bj" name). Profiles are kept. Press RST."
}

cmd_wifi_password() {  # [new password | --random]
  local layout; layout="$(device_layout)"
  [ "$layout" = unknown ] && die "the device doesn't run MeshBoot"
  local csv; csv="$(layout_csv "$layout")"
  local tmp; tmp="$(mktemp -d)"
  esp read_flash "$(descriptor_offset "$csv")" 0x1000 "$tmp/old.bin" >/dev/null

  if [ $# -eq 0 ]; then  # just show it
    python3 - "$tmp/old.bin" <<'EOF'
import json, sys
d = open(sys.argv[1], "rb").read()
pw = json.loads(d[8:8 + int.from_bytes(d[4:8], "little")]).get("wifi_password") if d[:4] == b"MBBD" else None
print(f"Wi-Fi mode password: {pw}" if pw else
      "This board shows a new Wi-Fi password each time, on its screen.")
EOF
    rm -rf "$tmp"
    return 0
  fi

  local pw="$1"
  [ "$pw" = --random ] && pw=""
  if [ -n "$pw" ] && { [ "${#pw}" -lt 8 ] || [ "${#pw}" -gt 63 ]; }; then
    rm -rf "$tmp"
    die "a Wi-Fi password must be 8 to 63 characters (Wi-Fi's own rule)"
  fi
  # Keep the rest of the descriptor exactly as it is on the device.
  python3 - "$tmp/old.bin" "$tmp/board.json" <<'EOF' || die "the device has no usable board descriptor"
import json, sys
d = open(sys.argv[1], "rb").read()
if d[:4] != b"MBBD":
    sys.exit(1)
board = json.loads(d[8:8 + int.from_bytes(d[4:8], "little")])
board.pop("wifi_password", None)  # the new one is passed separately, or none at all
json.dump(board, open(sys.argv[2], "w"))
EOF
  python3 "$INSPECT" --board-blob "$tmp/board.json" "$tmp/board.bin" $pw >/dev/null ||
    die "couldn't build the board descriptor"
  esp write_flash "$(descriptor_offset "$csv")" "$tmp/board.bin"
  rm -rf "$tmp"
  if [ -n "$pw" ]; then
    say "Wi-Fi mode password set to: $pw"
  else
    say "Wi-Fi mode will show a new password each time."
  fi
  say "Press RST."
}

cmd_backup() {
  local out="${1:-meshboot_backup_$(date +%Y%m%d_%H%M%S).bin}"
  say "Reading all 16 MB into $out (takes a few minutes)"
  esp read_flash 0x0 0x1000000 "$out"
  say "Saved $out"
}

cmd_restore() {
  [ -f "${1:-}" ] || die "usage: $0 restore <backup.bin>"
  confirm "This overwrites the whole board with $1."
  esp write_flash 0x0 "$1"
}

cmd_reset_store() {
  local layout; layout="$(device_layout)"
  [ "$layout" = unknown ] && die "can't tell which partition layout the device uses"
  local csv; csv="$(layout_csv "$layout")"
  echo
  echo "reset-store erases every profile: identities, keys, contacts, channels and"
  echo "settings saved by MeshBoot. The firmware stays; at the next start the launcher"
  echo "turns it back into profiles, and the first one keeps the data currently live"
  echo "on the board. Make a backup first ($0 backup) if you may want the rest back."
  echo
  confirm "Erase all saved profiles?"
  esp erase_region "$(part_offset "$csv" lstore)" "$(part_size "$csv" lstore)"
  say "Done. Press RST."
}

cmd_flash_slot() {
  local slot="${1:-}" file="${2:-}"
  [ -n "$slot" ] && [ -f "$file" ] || die "usage: $0 flash-slot <slot0|slot1|...> <firmware.bin>"
  local layout; layout="$(device_layout)"
  [ "$layout" = unknown ] && die "can't tell which partition layout the device uses"
  local csv; csv="$(layout_csv "$layout")"
  local off size
  off="$(part_offset "$csv" "$slot")"; size="$(part_size "$csv" "$slot")"
  [ -n "$off" ] || die "no partition called $slot in the $layout layout"
  cat <<EOF

flash-slot bypasses the launcher's safety checks. Only write a firmware of the
SAME kind the slot already holds (see "$0 list"). At its next start the launcher
re-checks the slot: same kind -> the profiles using it carry on with the new
version; different kind -> those profiles are blocked until fixed.

EOF
  confirm "Write $file to $slot?"
  local app; app="$(mktemp)"
  python3 "$INSPECT" --extract "$app" "$file"
  [ "$(wc -c <"$app")" -le $((size)) ] || { rm -f "$app"; die "firmware is larger than $slot"; }
  esp write_flash "$off" "$app"
  rm -f "$app"
  # Blank otadata so the next start goes to the launcher, which re-checks slots.
  esp erase_region "$(part_offset "$csv" otadata)" "$(part_size "$csv" otadata)"
  say "Done. Press RST; the launcher checks the slot at start-up."
}

# --- Wi-Fi API ------------------------------------------------------------------

urlenc() { python3 -c 'import sys,urllib.parse;print(urllib.parse.quote(sys.argv[1],safe=""))' "$1"; }

api() {  # path [curl args...]
  local path="$1"; shift
  local out
  out="$(curl -sS --max-time 180 -X POST -H "X-MeshBoot: 1" "$@" "http://$HOST$path")" ||
    die "can't reach MeshBoot at $HOST. Is the device in Wi-Fi mode and are you on its hotspot?"
  python3 - "$out" <<'EOF'
import json, sys
try:
    r = json.loads(sys.argv[1])
except ValueError:
    print("error: unexpected reply from device"); sys.exit(1)
print(("OK: " if r.get("ok") else "FAILED: ") + r.get("message", ""))
sys.exit(0 if r.get("ok") else 1)
EOF
}

cmd_list() {
  local out
  out="$(curl -sS --max-time 10 "http://$HOST/api/state")" ||
    die "can't reach MeshBoot at $HOST. Is the device in Wi-Fi mode and are you on its hotspot?"
  python3 - "$out" <<'EOF'
import json, sys
s = json.loads(sys.argv[1])
fw = {f["slot"]: f for f in s["firmware"]}
print(f"MeshBoot launcher {s['version']}\n")
print("Profiles:")
if not s["profiles"]:
    print("  (none yet)")
for p in s["profiles"]:
    f = fw.get(p["slot"])
    what = f"{f['familyLabel']} {f['version']}".strip() if f else "no firmware"
    flags = (" [default]" if p["isDefault"] else "") + (" [BLOCKED]" if p["blocked"] else "")
    print(f"  {p['name']:<28} {what:<22} {p['slot']:<6} id {p['id']}{flags}")
    if p["note"]:
        print(f"      {p['note']}")
print("\nFirmware slots:")
for sl in s["slots"]:
    f = fw.get(sl["label"])
    if f:
        users = ", ".join(f["users"])
        print(f"  {sl['label']:<6} {f['familyLabel']} {f['version']:<12} {f['length']/1048576:.2f} MB  used by: {users}")
    else:
        print(f"  {sl['label']:<6} free ({sl['size']/1048576:.1f} MB)")
st = s["store"]
print(f"\nSaved data: {st['used']/1048576:.2f} of {st['total']/1048576:.2f} MB")
if s.get("unsaved"):
    print("WARNING: the last session's data could not be saved (storage full).")
EOF
}

upload() {  # query file [--force]
  local q="$1" f="$2"
  [ -f "$f" ] || die "no such file: $f"
  python3 "$INSPECT" ${3:+"$3"} "$f" || die "the launcher would reject this file"
  say "Uploading $(basename "$f") (installing can take up to a minute)"
  api "/api/upload?$q" -F "file=@$f;filename=$(basename "$f")"
}

main() {
  local cmd="${1:-help}"; shift || true
  case "$cmd" in
    bootstrap)  cmd_bootstrap "$@" ;;
    launcher)   cmd_launcher ;;
    board)      cmd_board "$@" ;;
    boards)     for f in "$BOARDS_DIR"/*.json; do
                  printf '  %-18s %s\n' "$(basename "$f" .json)" "$(board_field "$f" name)"; done ;;
    wifi-password) cmd_wifi_password "$@" ;;
    backup)     cmd_backup "$@" ;;
    restore)    cmd_restore "$@" ;;
    reset-store) cmd_reset_store ;;
    flash-slot) cmd_flash_slot "$@" ;;
    inspect)    [ $# -ge 1 ] || die "usage: $0 inspect <file.bin>..."; python3 "$INSPECT" "$@" ;;
    list)       cmd_list ;;
    new)
      [ $# -ge 1 ] || die "usage: $0 new <file.bin> [name] [--force]"
      local nf="" nm="${2:-}"
      [ "${3:-}" = "--force" ] && nf=--force
      [ "$nm" = "--force" ] && { nf=--force; nm=""; }
      upload "mode=new&force=${nf:+1}&name=$(urlenc "$nm")" "$1" $nf ;;
    update)
      [ $# -ge 2 ] || die "usage: $0 update <profile> <file.bin> [--force]"
      local uf=""; [ "${3:-}" = "--force" ] && uf=--force
      upload "mode=update&profile=$(urlenc "$1")&force=${uf:+1}" "$2" $uf ;;
    rename)
      [ $# -ge 2 ] || die "usage: $0 rename <profile> <new name>"
      api "/api/rename?profile=$(urlenc "$1")&name=$(urlenc "${*:2}")" ;;
    default)    [ $# -ge 1 ] || die "usage: $0 default <profile>"
                api "/api/default?profile=$(urlenc "$*")" ;;
    delete)
      [ $# -ge 1 ] || die "usage: $0 delete <profile>"
      confirm "Delete profile \"$*\" and its keys, contacts and settings? This can't be undone."
      api "/api/delete?profile=$(urlenc "$*")" ;;
    start|boot) [ $# -ge 1 ] || die "usage: $0 start <profile>"
                api "/api/boot?profile=$(urlenc "$*")" ;;
    exit)       api "/api/exit" ;;
    help|-h|--help) sed -n '2,45p' "$0" | sed 's/^# \{0,1\}//' ;;
    *) die "unknown command '$cmd' (try: $0 help)" ;;
  esac
}

main "$@"
