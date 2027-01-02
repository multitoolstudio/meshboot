#!/usr/bin/env python3
"""Check a firmware file the same way the MeshBoot launcher does.

    python3 meshboot_inspect.py [--force] firmware.bin [more.bin ...]
    python3 meshboot_inspect.py --extract app.bin firmware.bin
    python3 meshboot_inspect.py --split-backup backup.bin outdir
    python3 meshboot_inspect.py --board-blob boards/x.json out.bin [wifi-password]

Prints the firmware family, version, app size and whether it fits a
2.5 MB (4-slot layout) or 3 MB (3-slot layout) slot. --force accepts QIO
images, like "force" on the device. Mirrors
installer::inspect() in launcher/src/installer.cpp - keep them in sync.
"""
import hashlib
import os
import re
import struct
import sys

APP_DESC_MAGIC = 0xABCD5432
CHIP_ID_ESP32S3 = 9
LAUNCHER_MARKER = b"meshboot-launcher-image-7f3a"
FAMILIES = {  # token -> weight; mirrors kFamilies in installer.cpp
    "meshtastic": {b"meshtastic": 1},
    "meshcore": {b"meshcore": 3},
    "rnode": {b"rnode": 3, b"reticulum": 3},
}
MIN_SCORE, MIN_RATIO = 3, 3
LABELS = {"meshtastic": "Meshtastic", "meshcore": "MeshCore", "rnode": "RNode"}
SLOT_4 = 0x280000
SLOT_3 = 0x300000


def looks_like_app(data, off):
    return (len(data) >= off + 256 and data[off] == 0xE9
            and struct.unpack_from("<I", data, off + 32)[0] == APP_DESC_MAGIC)


def display_version(name, desc):
    """Same rule as displayVersion() in installer.cpp."""
    m = re.search(r"(?<!\d)(\d+\.\d+(?:\.\d+)?)", name)
    if m:
        return m.group(1)
    return "" if desc.startswith("esp-idf") or len(desc) > 20 else desc


# Where a firmware adds N to the chip's address to get its Bluetooth address.
# Mirrors launcher/src/btaddr.cpp, which explains it.
BT_CODE = re.compile(rb"\x0C\x6C\xAB\xB1\xAD\x02\x81..\xE0\x08\x00\x32\x02\x05"
                     rb"([\x1B\x2B\x3B\x4B\x5B\x6B\x7B\x8B\x9B\xAB\xBB\xCB\xDB\xEB\xFB])"
                     rb"\x33\x32\x42\x05\xC6", re.S)
BT_NONE, BT_NOT_FOUND = 0, -2


def bt_offset(app):
    if b"ble_init" not in app.lower():
        return BT_NONE
    m = list(BT_CODE.finditer(app))
    return m[0].start(1) if len(m) == 1 and app[23] == 1 else BT_NOT_FOUND


def with_bt_number(app, number):
    """The same image with another Bluetooth address number (1 = as published)."""
    at = bt_offset(app)
    if at <= 0:
        return app
    out = bytearray(app[:-32])
    out[at] = number << 4 | 0x0B
    out[-1] ^= app[at] ^ out[at]
    return bytes(out) + hashlib.sha256(out).digest()


def u32(data, off):
    if off + 4 > len(data):
        raise ValueError("Firmware file is truncated.")
    return struct.unpack_from("<I", data, off)[0]


FLASH_MODES = {0: "QIO", 1: "QOUT", 2: "DIO", 3: "DOUT"}


def cstr(b):
    return b.split(b"\0", 1)[0].decode("ascii", "replace")


def inspect(data, force=False):
    info = {"merged": False}
    if len(data) < 1024:
        raise ValueError("File is too small to be firmware.")
    if looks_like_app(data, 0):
        off = 0
    else:
        # Merged image: the lowest-addressed app partition that holds an app.
        apps = []
        for e in range(96):
            p = 0x8000 + e * 32
            if p + 32 > len(data) or data[p:p + 2] != b"\xaa\x50":
                break
            if data[p + 2] == 0:  # app partition
                apps.append(u32(data, p + 4))
        off = next((o for o in sorted(apps) if looks_like_app(data, o)), None)
        if off is None:
            raise ValueError("Not an ESP32 firmware image (.bin).")
        info["merged"] = True
    hdr = data[off:off + 256]
    chip = struct.unpack_from("<H", hdr, 12)[0]
    if chip != CHIP_ID_ESP32S3:
        raise ValueError(f"Built for a different chip (chip id {chip}), not ESP32-S3.")
    segs = hdr[1]
    if not 0 < segs <= 16:
        raise ValueError("Firmware image header is damaged.")
    if hdr[2] in (0, 1) and not force:
        raise ValueError(f"Built for {FLASH_MODES[hdr[2]]} flash mode; the MeshBoot bootloader "
                         "needs DIO. Rebuild with DIO, or use force.")
    pos = 24
    for _ in range(segs):
        pos += 8 + u32(data, off + pos + 4)
        if off + pos > len(data):
            raise ValueError("Firmware file is truncated.")
    pos = (pos | 15) + 1
    if hdr[23] == 1:
        pos += 32
    if off + pos > len(data):
        raise ValueError("Firmware file is truncated.")
    app = data[off:off + pos]
    low = app.lower()
    scores = {f: sum(w * low.count(t) for t, w in toks.items()) for f, toks in FAMILIES.items()}
    ranked = sorted(scores.items(), key=lambda kv: -kv[1])
    (best_f, best_s), second = ranked[0], ranked[1][1]
    family = best_f if best_s >= MIN_SCORE and best_s >= second * MIN_RATIO else "unknown"
    info.update(
        offset=off, length=pos, flash_mode=FLASH_MODES.get(hdr[2], "?"), version=cstr(hdr[48:80]), project=cstr(hdr[80:112]),
        idf=cstr(hdr[144:176]), family=family, scores=scores,
        sha=hashlib.sha256(with_bt_number(app, 1)).hexdigest(), bt=bt_offset(app), launcher=LAUNCHER_MARKER in low)
    return info


def main(paths, force=False):
    rc = 0
    for path in paths:
        with open(path, "rb") as f:
            data = f.read()
        print(path)
        try:
            i = inspect(data, force)
        except ValueError as e:
            print(f"  REJECTED: {e}\n")
            rc = 1
            continue
        fam = LABELS.get(i["family"], "Unrecognised (custom)")
        print(f"  Family:   {fam}   scores {i['scores']}")
        ver = display_version(os.path.basename(path), i["version"])
        print(f"  Version:  {ver or '(not in file name)'}   (built with IDF {i['idf']})")
        kind = f"merged image, app at 0x{i['offset']:X}" if i["merged"] else "app image"
        print(f"  Size:     {i['length']:,} bytes ({i['length'] / 1048576:.2f} MB), {kind}, "
              f"{i['flash_mode']} flash")
        fits4 = "yes" if i["length"] <= SLOT_4 else "NO"
        fits3 = "yes" if i["length"] <= SLOT_3 else "NO"
        print(f"  Fits:     4-slot layout: {fits4}   3-slot layout: {fits3}")
        print("  Bluetooth: " + {BT_NONE: "none in this firmware",
                                 BT_NOT_FOUND: "shares the chip's address; forget the device on the "
                                               "phone when switching"}.get(
            i["bt"], "each profile gets an address of its own"))
        if i["launcher"]:
            print("  NOTE:     this is the MeshBoot launcher; install it with update.sh launcher")
        print(f"  SHA-256:  {i['sha']}\n")
    return rc


def extract(out, path):
    """Write just the app image (merged/factory images unwrapped) to `out`."""
    with open(path, "rb") as f:
        data = f.read()
    try:
        i = inspect(data)
    except ValueError as e:
        print(f"{path}: REJECTED: {e}", file=sys.stderr)
        return 1
    if i["launcher"]:
        print(f"{path}: this is the MeshBoot launcher, not a firmware.", file=sys.stderr)
        return 1
    with open(out, "wb") as f:
        f.write(data[i["offset"]:i["offset"] + i["length"]])
    print(f"{LABELS.get(i['family'], 'Unrecognised')} app, {i['length']:,} bytes -> {out}")
    return 0


def partition_table(data):
    """Parse the partition table at 0x8000 of a full-flash image."""
    parts = []
    for e in range(96):
        p = 0x8000 + e * 32
        if p + 32 > len(data) or data[p:p + 2] != b"\xaa\x50":
            break
        typ, sub = data[p + 2], data[p + 3]
        off, size = struct.unpack_from("<II", data, p + 4)
        label = data[p + 12:p + 28].split(b"\0", 1)[0].decode("ascii", "replace")
        parts.append({"label": label, "type": typ, "subtype": sub, "offset": off, "size": size})
    return parts


def split_backup(path, outdir):
    """Pull the firmware and its data partitions out of a full-flash backup
    (update.sh backup), for bootstrap --import. Writes app.bin, nvs.bin and
    spiffs.bin to outdir and prints 'nvs=<size> spiffs=<size>' last."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x10000:
        print("That isn't a full-flash backup (too small).", file=sys.stderr)
        return 1
    parts = partition_table(data)
    if not parts:
        print("No partition table found at 0x8000 - not a full-flash backup.", file=sys.stderr)
        return 1
    if any(p["label"] == "lstore" for p in parts):
        print("This backup is from a board already running MeshBoot. Use: update.sh restore",
              file=sys.stderr)
        return 1
    nvs = next((p for p in parts if p["type"] == 1 and p["subtype"] == 0x02), None)
    fs = (next((p for p in parts if p["type"] == 1 and p["label"] == "spiffs"), None) or
          next((p for p in parts if p["type"] == 1 and p["subtype"] in (0x81, 0x82, 0x83)), None))
    if not nvs or not fs:
        print("Backup has no nvs or spiffs partition to import.", file=sys.stderr)
        return 1
    try:
        i = inspect(data)
    except ValueError as e:
        print(f"No usable firmware in the backup: {e}", file=sys.stderr)
        return 1
    os.makedirs(outdir, exist_ok=True)
    for name, blob in (("app.bin", data[i["offset"]:i["offset"] + i["length"]]),
                       ("nvs.bin", data[nvs["offset"]:nvs["offset"] + nvs["size"]]),
                       ("spiffs.bin", data[fs["offset"]:fs["offset"] + fs["size"]])):
        with open(os.path.join(outdir, name), "wb") as f:
            f.write(blob)
    fam = LABELS.get(i["family"], "Unrecognised")
    print(f"Firmware: {fam}, {i['length']:,} bytes (from 0x{i['offset']:X})")
    print(f"Data:     nvs 0x{nvs['size']:X} at 0x{nvs['offset']:X}, "
          f"{fs['label']} 0x{fs['size']:X} at 0x{fs['offset']:X}")
    print(f"nvs={nvs['size']} spiffs={fs['size']}")
    return 0


def board_blob(path, out, password=None):
    """Board descriptor as the launcher reads it from the last 4 KB of its
    partition: "MBBD", length, compact JSON, zlib CRC-32, padded with 0xFF.
    Notes for people ("source", "what") are left out."""
    import json, zlib
    d = json.load(open(path))
    d.pop("source", None)
    for p in d.get("power", []):
        p.pop("what", None)
    if password:
        d["wifi_password"] = password
    body = json.dumps(d, separators=(",", ":")).encode()
    blob = b"MBBD" + struct.pack("<I", len(body)) + body + struct.pack("<I", zlib.crc32(body))
    if len(blob) > 4096:
        raise ValueError("board descriptor is larger than 4 KB")
    with open(out, "wb") as f:
        f.write(blob + b"\xff" * (4096 - len(blob)))
    return 0


if __name__ == "__main__":
    if len(sys.argv) in (4, 5) and sys.argv[1] == "--board-blob":
        sys.exit(board_blob(*sys.argv[2:]))
    if len(sys.argv) == 4 and sys.argv[1] == "--split-backup":
        sys.exit(split_backup(sys.argv[2], sys.argv[3]))
    if len(sys.argv) == 4 and sys.argv[1] == "--extract":
        sys.exit(extract(sys.argv[2], sys.argv[3]))
    args = sys.argv[1:]
    force = "--force" in args
    args = [a for a in args if a != "--force"]
    if not args:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(args, force))
