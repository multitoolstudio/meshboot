#!/usr/bin/env python3
"""Read the launcher's profile store (lstore) out of a flash image.

    inspect_store.py image.bin --layout tbeam1w   (or --board tbeam-1w)
    inspect_store.py image.bin --layout tbeam1w --verify <profile-id> spiffs=expected.bin
    inspect_store.py image.bin --layout tbeam1w --export dir/

Works on a full-flash backup too (tools/update.sh backup). --export writes each
profile's saved data as plain partition images, one directory per profile.

Prints state.json, slots.json and every profile with its snapshot sizes.
--verify rebuilds what a restore of that profile would write to a partition
(sparse image -> full partition, dropped sectors erased) and compares it to
an expected image; for LittleFS it compares the files instead, and for SPIFFS
the pages that aren't deleted, since dropped stale data legitimately differs. Needs: pip install littlefs-python
"""
import argparse, hashlib, json, os, struct, sys
try:
    from littlefs import LittleFS
except ImportError:
    raise SystemExit("This needs littlefs-python: pip install --user littlefs-python\n"
                     "(or in a venv: python3 -m venv ~/.venv/meshboot && "
                     "~/.venv/meshboot/bin/pip install littlefs-python)")
sys.path.insert(0, os.path.dirname(__file__))
from build_image import LAYOUTS, csv_of, layout, layout_of


def unsparse(blob):
    """MBS1 snapshot -> full partition image. Checks size and SHA-256 like the launcher."""
    magic, psize, ss, n, ne = struct.unpack_from("<4sIIII", blob, 0)
    assert magic == b"MBS1", f"not a complete MeshBoot snapshot (magic {magic!r})"
    bm = blob[52:52 + (n + 7) // 8]
    assert len(blob) == 52 + len(bm) + ne * ss, "snapshot is truncated"
    h, pos = hashlib.sha256(), 52 + len(bm)
    for i in range(n):
        if bm[i // 8] >> (i % 8) & 1:
            h.update(struct.pack("<I", i) + blob[pos:pos + ss])
            pos += ss
    h.update(bm)
    assert h.digest() == blob[20:52], "snapshot SHA-256 mismatch"
    pos = 52 + len(bm)
    out = bytearray(b"\xff" * psize)
    for i in range(n):
        if bm[i // 8] >> (i % 8) & 1:
            out[i * ss:(i + 1) * ss] = blob[pos:pos + ss]
            pos += ss
    return bytes(out), ne, n


def spiffs_magic_ok(img, b):
    magic = struct.unpack_from("<H", img, b * 4096 + 252)[0]
    return magic == (0x20140529 ^ 256 ^ (len(img) // 4096 - b)) & 0xFFFF


def is_spiffs(img):
    """Like isSpiffs() in workspace.cpp: one block may lack its magic number."""
    return sum(not spiffs_magic_ok(img, b) for b in range(len(img) // 4096)) <= 1


def spiffs_reduce(img):
    """What the launcher saves of a SPIFFS partition: the contents of deleted
    pages dropped, blocks with no live page erased. Mirrors dropDeadPages()."""
    out = bytearray(img)
    for b in range(len(img) // 4096):
        if not spiffs_magic_ok(img, b):
            continue
        o = b * 4096
        lut = struct.unpack_from("<15H", img, o)
        if all(x in (0, 0xFFFF) for x in lut):
            out[o:o + 30] = b"\xff" * 30
            out[o + 256:o + 4096] = b"\xff" * 3840
            continue
        for i, x in enumerate(lut):
            if x == 0:
                out[o + (i + 1) * 256:o + (i + 2) * 256] = b"\xff" * 256
    return bytes(out)


def lfs_files(buf, blocks):
    fs = LittleFS(block_size=4096, block_count=blocks, mount=False)
    fs.context.buffer = bytearray(buf)
    fs.mount()
    out = {}
    for root, _, files in fs.walk("/"):
        for f in files:
            p = root.rstrip("/") + "/" + f
            out[p] = fs.open(p, "rb").read()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--layout", choices=LAYOUTS)
    ap.add_argument("--board", help="take the layout from this board descriptor")
    ap.add_argument("--export", metavar="DIR", help="write every profile's saved data here")
    ap.add_argument("--verify", nargs="+", metavar=("ID", "PART=FILE"))
    a = ap.parse_args()
    parts = layout(csv_of(layout_of(a.board, a.layout)))
    d = open(a.image, "rb").read()
    off, size = parts["lstore"]
    fs = LittleFS(block_size=4096, block_count=size // 4096, mount=False)
    fs.context.buffer = bytearray(d[off:off + size])
    fs.mount()
    for p in ("/state.json", "/slots.json"):
        print(p, fs.open(p, "r").read() if p[1:] in fs.listdir("/") else "(missing)")
    if "profiles" in fs.listdir("/"):
        for pid in fs.listdir("/profiles"):
            print(f"\nprofile {pid}:", fs.open(f"/profiles/{pid}/profile.json", "r").read())
            for f in fs.listdir(f"/profiles/{pid}"):
                blob = fs.open(f"/profiles/{pid}/{f}", "rb").read()
                note, full = "", None
                if f.endswith(".img"):
                    try:
                        full, kept, total = unsparse(blob)
                        note = f"  ok, {kept}/{total} units of {struct.unpack_from('<I', blob, 8)[0]} B"
                    except AssertionError as e:
                        note = f"  BAD: {e}"
                print(f"  {f:14} {len(blob):>9} bytes{note}")
                if a.export and full:  # damaged snapshots are reported, not written
                    name = json.loads(fs.open(f"/profiles/{pid}/profile.json", "r").read())["name"]
                    d = os.path.join(a.export, f"{name} ({pid})")
                    os.makedirs(d, exist_ok=True)
                    open(os.path.join(d, f[:-4] + ".bin"), "wb").write(full)
                    print(f"{'':17}-> {d}/{f[:-4]}.bin")
    if a.verify:
        pid, checks = a.verify[0], a.verify[1:]
        ok = True
        for c in checks:
            part, path = c.split("=", 1)
            got, kept, total = unsparse(fs.open(f"/profiles/{pid}/{part}.img", "rb").read())
            want = open(path, "rb").read()
            psize = parts[part][1]
            if want[8:16] == b"littlefs" or want[4096 + 8:4096 + 16] == b"littlefs":
                same = lfs_files(got, psize // 4096) == lfs_files(want, psize // 4096)
                how = "files"
            elif is_spiffs(want):
                same, how = got == spiffs_reduce(want), "live pages"
            else:
                same, how = got == want, "bytes"
            print(f"verify {part}: kept {kept}/{total} units, {how} {'MATCH' if same else 'DIFFER'}")
            ok &= same
        sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
