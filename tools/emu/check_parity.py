#!/usr/bin/env python3
"""Check that tools/meshboot_inspect.py still mirrors the launcher's installer.

    check_parity.py [firmware.bin ...]

Compares the family table and thresholds in launcher/src/installer.cpp with
meshboot_inspect.py, then (optionally) prints how the inspector classifies the
given release files so they can be compared with what the device reports.
"""
import os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import meshboot_inspect as mi  # noqa: E402

src = open(os.path.join(ROOT, "launcher", "src", "installer.cpp")).read()
table = src[src.index("kFamilies[] = {"):src.index("};", src.index("kFamilies[] = {"))]
cpp = {}
for fam, toks in re.findall(r'\{"(\w+)",\s*\{(.*?)\}\},', table):
    cpp[fam] = {t.encode(): int(w) for t, w in re.findall(r'\{"(\w+)",\s*(\d+)\}', toks)}
consts = {k: int(v) for k, v in re.findall(r"k(MinScore|MinRatio) = (\d+)", src)}
marker = re.search(r'LAUNCHER_MARKER\s+"([^"]+)"',
                   open(os.path.join(ROOT, "launcher", "src", "config.h")).read()).group(1)

ok = True
for what, a, b in (("families", cpp, mi.FAMILIES),
                   ("thresholds", (consts["MinScore"], consts["MinRatio"]), (mi.MIN_SCORE, mi.MIN_RATIO)),
                   ("launcher marker", marker.encode(), mi.LAUNCHER_MARKER)):
    same = a == b
    ok &= same
    print(f"{what}: {'same' if same else f'DIFFERENT: installer.cpp {a} vs inspector {b}'}")

for path in sys.argv[1:]:
    try:
        i = mi.inspect(open(path, "rb").read(), force=True)
        print(f"{os.path.basename(path)}: {i['family']} {i['flash_mode']} {i['length']:,} B")
    except ValueError as e:
        print(f"{os.path.basename(path)}: rejected: {e}")
sys.exit(0 if ok else 1)
