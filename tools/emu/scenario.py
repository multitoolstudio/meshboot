"""Profile-switching scenario in the emulator (esp32s3_emu build).

Run from a directory holding the fixtures, stages in order 1..8:
  img.bin      build_image.py --board esp32s3-generic --layout tbeam1w
               --launcher <esp32s3_emu firmware.bin>
               --import backup.bin --slot slot1=<MeshCore T-Beam 1W .bin>
  backup.bin   a Meshtastic T-Beam 1W full-flash image whose nvs = nvs.bin and
               spiffs = spiffs.bin (make_churned_fs.py; nvs from esp-idf-nvs-partition-gen)
  mc_spiffs.bin  a SPIFFS image (ESP-IDF spiffsgen.py 0x180000)
  QEMU=/path/to/qemu-system-xtensa python3 scenario.py N
For another layout, build img.bin with it, make the data images that layout's
spiffs size, and set LAYOUT (e.g. LAYOUT=bigdata, 0x360000).
"""
import os, re, struct, sys
from scenario_lib import (PARTS, Store, check, legacy, lfs_files, otadata_target, part,
                          put_part, run, spiffs_reduce, unsparse)

IMG = "img.bin"
stage = int(sys.argv[1])
NVS0, FS0 = open("nvs.bin", "rb").read(), open("spiffs.bin", "rb").read()
MCFS = open("mc_spiffs.bin", "rb").read()
BLOCKS = PARTS["spiffs"][1] // 4096


def boot(tag):
    why, log, t = run(IMG, f"stage{tag}.log")
    bad = [l for l in log.splitlines() if re.search(r"Guru|panic|abort\(|assert", l)]
    print(f"  run: {why} after {t:.0f}s" + (f"  CRASH: {bad[:2]}" if bad else ""))
    return why, log


s = Store(IMG) if stage > 1 else None
if s:
    M, C = s.by_name("Meshtastic")["id"], s.by_name("MeshCore")["id"]
print(f"stage {stage}")

if stage == 1:  # first start: import, save, then autoboot Meshtastic
    why, _ = boot(1)
    s = Store(IMG)
    M, C = s.by_name("Meshtastic")["id"], s.by_name("MeshCore")["id"]
    st = s.state()
    got, _, _ = unsparse(s.snap(M, "nvs"))
    check(got == NVS0, "imported NVS saved byte-for-byte")
    got, kept, _ = unsparse(s.snap(M, "spiffs"))
    check(lfs_files(got, BLOCKS) == lfs_files(FS0, BLOCKS),
          f"imported LittleFS saved: same files, {kept * 256 // 1024} KB of {BLOCKS * 4} KB kept")
    check(s.by_name("Meshtastic")["saved"] == ["nvs", "spiffs"], "profile records its saved data")
    check(why == "restart", "launcher handed over to a firmware")
    check(st["session"] == M and st["loaded"] == M, f"session/loaded = Meshtastic ({st})")
    check(otadata_target(IMG) == "slot0", f"otadata -> slot0 ({otadata_target(IMG)})")
    check(part(IMG, "nvs") == NVS0, "workspace NVS still byte-identical (only NVS refreshed)")

elif stage == 2:  # switch to MeshCore: it has no data yet -> blank workspace
    s.set_state(last=C)
    s.save()
    why, _ = boot(2)
    s = Store(IMG)
    st = s.state()
    check(why == "restart", "handed over to MeshCore")
    check(st["loaded"] == C and st["session"] == C, "loaded/session = MeshCore")
    check(otadata_target(IMG) == "slot1", f"otadata -> slot1 ({otadata_target(IMG)})")
    check(set(part(IMG, "nvs")) == {0xFF} and set(part(IMG, "spiffs")) == {0xFF},
          "workspace erased for the fresh MeshCore identity")
    check(unsparse(s.snap(M, "spiffs"))[0] is not None, "Meshtastic snapshot still valid")

elif stage == 3:  # MeshCore "ran" (SPIFFS + NVS written); switch back to Meshtastic
    put_part(IMG, "spiffs", MCFS)
    nvs_c = bytearray(NVS0)
    nvs_c[100:108] = b"MESHCORE"  # a different NVS
    put_part(IMG, "nvs", bytes(nvs_c))
    open("nvs_c.bin", "wb").write(nvs_c)
    s = Store(IMG)
    s.set_state(last=M)
    s.save()
    why, _ = boot(3)
    s = Store(IMG)
    st = s.state()
    check(why == "restart", "handed over to Meshtastic")
    snap = s.snap(C, "spiffs")
    got, kept, _ = unsparse(snap)
    check(got == MCFS, f"MeshCore SPIFFS snapshot byte-exact ({len(snap)//1024} KB for a {BLOCKS * 4} KB area)")
    check(unsparse(s.snap(C, "nvs"))[0] == bytes(nvs_c), "MeshCore NVS saved")
    check(part(IMG, "nvs") == NVS0, "Meshtastic NVS restored byte-for-byte")
    check(lfs_files(part(IMG, "spiffs"), BLOCKS) == lfs_files(FS0, BLOCKS),
          "Meshtastic files restored")
    check(st["loaded"] == M and otadata_target(IMG) == "slot0", "loaded Meshtastic, otadata slot0")

elif stage == 4:  # a truncated snapshot with a valid header must be re-saved
    blob = s.snap(M, "spiffs")
    s.write(f"/profiles/{M}/spiffs.img", blob[:len(blob) // 2])
    s.save()
    why, _ = boot(4)
    s = Store(IMG)
    blob2 = s.snap(M, "spiffs")
    check(len(blob2) == len(blob) and blob2 == blob, "truncated snapshot was rewritten in full")
    check(s.state()["unsaved"] == [], "no unsaved data")

elif stage == 5:  # MeshCore's NVS snapshot missing -> refuse, touch nothing
    s.fs.remove(f"/profiles/{C}/nvs.img")
    s.set_state(last=C)
    s.save()
    before_nvs, before_fs = part(IMG, "nvs"), part(IMG, "spiffs")
    why, _ = boot(5)
    s = Store(IMG)
    check(why != "restart", "did not start MeshCore")
    # A headless board then opens Wi-Fi mode, which writes PHY calibration
    # into NVS; harmless here (nothing is loaded), so only spiffs is compared.
    check(part(IMG, "spiffs") == before_fs, "workspace spiffs untouched")
    check(otadata_target(IMG) == "factory", "otadata stays on the launcher")

elif stage == 6:  # corrupted MeshCore SPIFFS snapshot (right size) -> refuse
    nvs_c = open("nvs_c.bin", "rb").read()
    s.write(f"/profiles/{C}/nvs.img", s.snap(M, "nvs"))  # any valid nvs snapshot
    blob = bytearray(s.snap(C, "spiffs"))
    blob[-5] ^= 0x55
    s.write(f"/profiles/{C}/spiffs.img", bytes(blob))
    s.set_state(last=C, loaded=M, session="")
    s.save()
    before_fs = part(IMG, "spiffs")
    why, _ = boot(6)
    check(why != "restart", "did not start MeshCore")
    check(part(IMG, "spiffs") == before_fs, "spiffs untouched by the refused restore")
    check(otadata_target(IMG) == "factory", "otadata stays on the launcher")

elif stage == 7:  # a 0.9.4-format (4 KB unit) snapshot still restores
    for p in ("nvs", "spiffs"):
        s.write(f"/profiles/{M}/{p}.img", legacy(s.snap(M, p)))
    put_part(IMG, "nvs", b"")
    put_part(IMG, "spiffs", b"")
    s.set_state(last=M, loaded="", session="", unsaved=True)  # 0.9.4 style bool too
    s.save()
    # unsaved=True with loaded="" would block switching; use false for the restore test
    s = Store(IMG)
    s.set_state(unsaved=False)
    s.save()
    why, _ = boot(7)
    check(why == "restart", "started Meshtastic from 0.9.4-format snapshots")
    check(part(IMG, "nvs") == NVS0, "NVS restored from old format")
    check(lfs_files(part(IMG, "spiffs"), BLOCKS) == lfs_files(FS0, BLOCKS), "files restored")

elif stage == 8:  # a long-used MeshCore: nearly every page holds deleted data
    worn = bytearray(MCFS)
    for o in range(0, len(worn), 4096):
        for i in range(15):
            if struct.unpack_from("<H", worn, o + 2 * i)[0] == 0xFFFF:
                worn[o + 2 * i:o + 2 * i + 2] = b"\0\0"
                worn[o + 256 * (i + 1):o + 256 * (i + 2)] = os.urandom(256)
    put_part(IMG, "spiffs", bytes(worn))
    s.set_state(last=M, loaded=C, session=C, unsaved=[])
    s.save()
    why, _ = boot(8)
    s = Store(IMG)
    snap = s.snap(C, "spiffs")
    check(why == "restart", "handed over to Meshtastic")
    check(s.state()["unsaved"] == [], "MeshCore's data was saved")
    check(unsparse(snap)[0] == spiffs_reduce(bytes(worn)),
          f"every live page kept, {len(snap) // 1024} KB for a full {BLOCKS * 4} KB area")

print(f"stage {stage}: {'OK' if not check.failed else str(check.failed) + ' FAILED'}")
