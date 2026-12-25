#!/usr/bin/env python3
"""Say in a few lines how full a MeshBoot board's profile storage is, and why.

    tools/update.sh backup backup.bin
    tools/diagnose.py backup.bin          (needs: pip install littlefs-python)

Reads a full-flash backup and changes nothing. Prints no keys or settings.
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "emu")]
from inspect_store import LittleFS, is_spiffs, spiffs_reduce, unsparse  # noqa: E402
from meshboot_inspect import partition_table  # noqa: E402

RESERVE = 64 * 1024  # what the launcher keeps free, see workspace.cpp


def pages_kb(img):
    blank = b"\xff" * 256
    return sum(img[i:i + 256] != blank for i in range(0, len(img), 256)) // 4


def lfs(buf):
    fs = LittleFS(block_size=4096, block_count=len(buf) // 4096, mount=False)
    fs.context.buffer = bytearray(buf)
    fs.mount()
    return fs


def read(fs, path):
    with fs.open(path, "rb") as f:
        return f.read()


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    data = open(sys.argv[1], "rb").read()
    parts = {p["label"]: data[p["offset"]:p["offset"] + p["size"]] for p in partition_table(data)}
    if len(data) != 0x1000000 or "lstore" not in parts:
        sys.exit("not a full 16 MB backup of a MeshBoot board")
    i = data.find(b"MeshBoot-version=")
    print("launcher ", data[i + 17:i + 25].split(b"\0")[0].decode("ascii", "replace") if i >= 0 else "?")

    store = parts["lstore"]
    try:
        fs = lfs(store)
        state = json.loads(read(fs, "/state.json"))
    except Exception as e:
        sys.exit(f"store     UNREADABLE: {e}")
    free = len(store) // 1024 - fs.used_block_count * 4
    print(f"store     {len(store) // 1024} KB, {free} KB free")
    names, old = {}, 0
    for pid in fs.listdir("/profiles"):
        try:
            names[pid] = json.loads(read(fs, f"/profiles/{pid}/profile.json"))["name"]
        except Exception as e:
            print(f"profile   {pid}: profile.json unreadable ({e})")
            continue
        note = []
        for f in sorted(fs.listdir(f"/profiles/{pid}")):
            if not f.endswith(".img"):
                continue
            blob = read(fs, f"/profiles/{pid}/{f}")
            try:
                unsparse(blob)
                ok = "ok"
            except Exception:
                ok = "INCOMPLETE"
            note.append(f"{f} {len(blob) // 1024} KB {ok}")
            if pid == state.get("loaded") and f == "spiffs.img":
                old = len(blob) // 1024
        print(f"profile   {names[pid]}: {', '.join(note) or 'no saved data'}")
    print(f"state     loaded={names.get(state.get('loaded'), '-')} "
          f"session={names.get(state.get('session'), '-')} default={names.get(state.get('last'), '-')} "
          f"unsaved={state.get('unsaved')}")

    live = parts["spiffs"]
    raw = pages_kb(live)
    if is_spiffs(live):
        need = pages_kb(spiffs_reduce(live))
        print(f"live data SPIFFS: {raw} KB non-empty, {need} KB of it in use")
        room = free + old - RESERVE // 1024
        print(f"verdict   1.0.0 needs about {2 * raw} KB to save this, 1.0.1 {need} KB; "
              f"there are {room} KB")
    elif b"littlefs" in live[:8192]:
        try:
            print(f"live data LittleFS: {lfs(live).used_block_count * 4} KB in use")
        except Exception as e:
            print(f"live data LittleFS, does not mount: {e}")
    else:
        print(f"live data no known filesystem, {raw} KB non-empty")


if __name__ == "__main__":
    main()
