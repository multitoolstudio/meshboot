#!/usr/bin/env python3
"""Make a LittleFS image that looks like a long-used Meshtastic data area:
~490 KB of live files, but (after hundreds of node-DB rewrites) nearly every
block holds data. This is what exposed the "storage full" bug.

    make_churned_fs.py out.bin [--size 0x180000] [--rewrites 400]
"""
import argparse, os, random
try:
    from littlefs import LittleFS
except ImportError:
    raise SystemExit("This needs littlefs-python: pip install --user littlefs-python\n"
                     "(or in a venv: python3 -m venv ~/.venv/meshboot && "
                     "~/.venv/meshboot/bin/pip install littlefs-python)")

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--size", default="0x180000")
ap.add_argument("--rewrites", type=int, default=400)
a = ap.parse_args()
random.seed(1)
fs = LittleFS(block_size=4096, block_count=int(a.size, 0) // 4096, name_max=64)
fs.makedirs("/static", exist_ok=True)
fs.makedirs("/prefs", exist_ok=True)
for i in range(6):
    with fs.open(f"/static/asset{i}.js.gz", "wb") as f:
        f.write(os.urandom(75_000))
for n in range(a.rewrites):
    with fs.open("/prefs/nodes.proto", "wb") as f:
        f.write(os.urandom(50_000 + random.randint(0, 2000)))
    if n % 10 == 0:
        with fs.open("/prefs/config.proto", "wb") as f:
            f.write(os.urandom(400))
img = bytes(fs.context.buffer)
open(a.out, "wb").write(img)
used = sum(1 for i in range(0, len(img), 4096) if img[i:i + 4096] != b"\xff" * 4096)
print(f"wrote {a.out}: {used * 4096 / 1048576:.2f} MB of {len(img) / 1048576:.2f} MB non-empty")
