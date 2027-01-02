#!/usr/bin/env python3
"""Compose a 16 MB flash image the way `update.sh bootstrap` would write it.

    build_image.py out.bin [--board tbeam-1w | --descriptor x.json | --layout L]
        [--launcher firmware.bin]
        [--slot slot0=app.bin ...] [--nvs nvs.bin] [--spiffs spiffs.bin]
        [--import backup.bin] [--corrupt-drive]

Offsets come from the board's partition CSV, so images always match the real
layout. --import splits a full-flash backup exactly like bootstrap --import.
Run the result with run_qemu.sh; read the launcher's store with inspect_store.py.
"""
import argparse, json, os, sys, tempfile, subprocess

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LAYOUTS = ("4slot", "3slot", "tbeam1w", "bigdata")


def layout_of(board=None, layout=None):
    """Layout name from --layout, else the board descriptor's default."""
    if layout:
        return layout
    if board:
        return json.load(open(os.path.join(ROOT, "boards", board + ".json")))["layout"]
    return "4slot"


def csv_of(name):
    return os.path.join(ROOT, "launcher", "partitions", f"partitions_{name}.csv")


def layout(csv):
    parts = {}
    for line in open(csv):
        if not line.strip() or line.startswith("#"):
            continue
        name, typ, sub, off, size = [c.strip() for c in line.split(",")[:5]]
        parts[name] = (int(off, 16), int(size, 16))
    return parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--board", help="board descriptor in boards/ (written like update.sh does)")
    ap.add_argument("--descriptor", help="any descriptor JSON file instead of --board")
    ap.add_argument("--layout", choices=LAYOUTS, help="default: the board's")
    ap.add_argument("--wifi-password", help="stored in the descriptor (boards without a display)")
    ap.add_argument("--launcher", help="launcher .bin (default: your build, else prebuilt)")
    ap.add_argument("--slot", action="append", default=[], help="slotN=file.bin")
    ap.add_argument("--nvs"); ap.add_argument("--spiffs")
    ap.add_argument("--import", dest="imp", help="full-flash backup to import")
    ap.add_argument("--corrupt-drive", action="store_true", help="fill the drive's FAT area with garbage")
    ap.add_argument("--corrupt-descriptor", action="store_true", help="flip a byte of the descriptor")
    a = ap.parse_args()

    lay = layout_of(a.board, a.layout)
    parts = layout(csv_of(lay))
    build = os.path.join(ROOT, "launcher", ".pio", "build", "esp32s3")
    if not os.path.exists(os.path.join(build, "firmware.bin")):
        build = os.path.join(ROOT, "launcher", "prebuilt", "esp32s3")
    img = bytearray(b"\xff" * 0x1000000)

    def put(off, path, limit=None):
        data = open(path, "rb").read()
        if limit is not None and len(data) > limit:
            sys.exit(f"{path} ({len(data)} bytes) is larger than its partition ({limit})")
        img[off:off + len(data)] = data

    put(0x0, os.path.join(ROOT, "bootloader", "bootloader.bin"), 0x8000)
    put(0x8000, os.path.join(build, "layouts", lay + ".bin"))
    put(parts["factory"][0], a.launcher or os.path.join(build, "firmware.bin"), parts["factory"][1] - 4096)
    desc = a.descriptor or (a.board and os.path.join(ROOT, "boards", a.board + ".json"))
    if desc:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        from meshboot_inspect import board_blob
        blob = os.path.join(tempfile.mkdtemp(), "board.bin")
        board_blob(desc, blob, a.wifi_password)
        off = parts["factory"][0] + parts["factory"][1] - 4096
        put(off, blob)
        if a.corrupt_descriptor:
            img[off + 20] ^= 0x01

    if a.imp:
        tmp = tempfile.mkdtemp()
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "meshboot_inspect.py"),
                        "--split-backup", a.imp, tmp], check=True)
        a.slot.insert(0, f"slot0={tmp}/app.bin")
        a.nvs = a.nvs or f"{tmp}/nvs.bin"
        a.spiffs = a.spiffs or f"{tmp}/spiffs.bin"
    for s in a.slot:
        name, path = s.split("=", 1)
        put(parts[name][0], path, parts[name][1])
    if a.nvs:
        put(parts["nvs"][0], a.nvs, parts["nvs"][1])
    if a.spiffs:
        put(parts["spiffs"][0], a.spiffs, parts["spiffs"][1])
    if a.corrupt_drive:
        off = parts["drive"][0]
        img[off:off + 0x20000] = os.urandom(0x20000)
    open(a.out, "wb").write(img)
    print(f"wrote {a.out} ({lay} layout, descriptor {desc or 'none'}, "
          f"launcher from {a.launcher or os.path.relpath(build, ROOT)})")


if __name__ == "__main__":
    main()
