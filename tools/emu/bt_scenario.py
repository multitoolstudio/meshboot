"""Bluetooth addresses in the emulator (esp32s3_emu build).

  QEMU=/path/to/qemu-system-xtensa python3 bt_scenario.py WORKDIR \\
      <esp32s3_emu firmware.bin> <macprint firmware.bin> <Meshtastic .bin> <MeshCore repeater .bin> <RNode .bin>

macprint/ holds a stand-in firmware that prints the Bluetooth address it gets;
the launcher takes it for MeshCore. The T-Beam 1W layout is used.
"""
import hashlib, json, os, re, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]
import meshboot_inspect as mi
from scenario_lib import Store, check, otadata_target, part, put_part, run

work, launcher, *fw, rnode = [os.path.abspath(p) for p in sys.argv[1:]]
os.makedirs(work, exist_ok=True)
os.chdir(work)
IMG = "img.bin"
STOCK = [open(f, "rb").read() for f in fw]
SLOTS = ("slot0", "slot1", "slot2")


def number(slot):
    """The slot's number, after checking that the rest of the image is as published."""
    i = SLOTS.index(slot)
    app = part(IMG, slot)[:len(STOCK[i])]
    at = mi.bt_offset(app)
    n = app[at] >> 4 if at > 0 else 0
    check(app == (mi.with_bt_number(STOCK[i], n) if n else STOCK[i]),
          f"{slot} is the published image" + (f" with number {n}, checksum and hash right" if n else ", untouched"))
    return n


def boot(tag, until=None):
    why, log, t = run(IMG, f"bt{tag}.log", until=until, restarts=99 if until else 2)
    bad = [l for l in log.splitlines() if re.search(r"Guru|panic|abort\(|assert", l)]
    print(f"  run: {why} after {t:.0f}s" + (f"  CRASH: {bad[:2]}" if bad else ""))
    check(not bad, "no crash")
    return log


def address(log):
    m = re.search(r"MACPRINT chip (\w\w) bluetooth (\w\w)", log)
    return (int(m[2], 16) - int(m[1], 16)) % 256 if m else None


def start(pid):
    s = Store(IMG)
    s.set_state(last=pid)
    s.save()


def stage(text):
    print(f"\n{text}")


stage("1. first start: three firmwares become profiles, the first one runs")
args = [sys.executable, os.path.join(HERE, "build_image.py"), IMG, "--board", "esp32s3-generic",
        "--layout", "tbeam1w", "--launcher", launcher]
for s, f in zip(SLOTS, fw):
    args += ["--slot", f"{s}={f}"]
subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
log = boot(1, "MACPRINT")
s = Store(IMG)
by_slot = {p["slot"]: p for p in s.profiles().values()}
A, MT, REP = (by_slot[x] for x in SLOTS)
check((A["bt"], MT["bt"], REP["bt"]) == (1, 2, 0), f"numbers {A['bt']}, {MT['bt']}, repeater {REP['bt']}")
check(address(log) == 1, f"firmware runs with the chip's address + {address(log)}")
check([number(x) for x in SLOTS] == [1, 1, 0], "nothing patched yet")

stage("2. a second identity on the same firmware gets another address")
B = dict(A, id="b0b0b0b0", name="Second", bt=7, created=9, saved=[])
s = Store(IMG)
s.fs.mkdir("/profiles/b0b0b0b0")
s.write("/profiles/b0b0b0b0/profile.json", json.dumps(B))
s.save()
start(B["id"])
log = boot(2, "MACPRINT")
check(address(log) == 7, f"firmware runs with the chip's address + {address(log)}")
check(number("slot0") == 7, "slot0 has number 7")

stage("3. and back: the image is the published one again")
start(A["id"])
log = boot(3, "MACPRINT")
check(address(log) == 1, f"firmware runs with the chip's address + {address(log)}")
check(part(IMG, "slot0")[:len(STOCK[0])] == STOCK[0], "slot0 is byte-identical to the download")

stage("4. Meshtastic (official image) gets its number")
start(MT["id"])
boot(4)
check(number("slot1") == 2 and otadata_target(IMG) == "slot1", "slot1 has number 2 and is started")
check(not any(p["blocked"] for p in Store(IMG).profiles().values()), "no profile is blocked")

stage("5. MeshCore repeater: no Bluetooth, nothing changes")
start(REP["id"])
boot(5)
check(number("slot2") == 0 and otadata_target(IMG) == "slot2", "slot2 is started untouched")

stage("6. power cut while the address was being changed")
new = mi.with_bt_number(STOCK[0], 7)
pad = new + b"\xff" * (-len(new) % 4096)
at = mi.bt_offset(new)
secs = sorted({at // 4096 * 4096, (len(new) - 33) // 4096 * 4096, (len(new) - 1) // 4096 * 4096})
j = struct.pack("<4s16sI", b"MBJ1", b"slot0", len(secs)) + b"".join(
    struct.pack("<I", o) + pad[o:o + 4096] for o in secs)
s = Store(IMG)
s.write("/bt.journal", j + hashlib.sha256(j).digest())
s.save()
broken = bytearray(STOCK[0])
broken[secs[0]:secs[0] + 4096] = b"\xff" * 4096  # erased, not written yet
put_part(IMG, "slot0", bytes(broken))
start(B["id"])
log = boot(6, "MACPRINT")
check(number("slot0") == 7 and address(log) == 7, f"finished at the next start, runs with + {address(log)}")
check(not Store(IMG).exists("/bt.journal"), "the journal is gone")

stage("7. a damaged journal is ignored")
s = Store(IMG)
s.write("/bt.journal", j + b"\0" * 32)
s.save()
start(A["id"])
log = boot(7, "MACPRINT")
check(address(log) == 1, f"runs with + {address(log)}")
check(not Store(IMG).exists("/bt.journal"), "the journal is gone")

stage("8. update from a launcher that knew nothing of this")
s = Store(IMG)
d = json.loads(s.read("/slots.json"))
for x in d["slots"]:
    x.pop("bt")
s.write("/slots.json", json.dumps(d))
for pid, p in s.profiles().items():
    p.pop("bt")
    s.write(f"/profiles/{pid}/profile.json", json.dumps(p))
st = s.state()
st.pop("btNext")
s.write("/state.json", json.dumps(st))
s.save()
for x, img in zip(SLOTS, STOCK):
    put_part(IMG, x, img)
log = boot(8, "MACPRINT")
p = {q["id"]: q["bt"] for q in Store(IMG).profiles().values()}
check(p[A["id"]] == 1 and address(log) == 1, "the profile in use keeps its address, and its pairing")
check(sorted([p[B["id"]], p[MT["id"]]]) == [2, 3] and p[REP["id"]] == 0, f"the others get their own: {sorted(p.values())}")

stage("9. the same update with an RNode, which has approved its own firmware hash")
STOCK[1] = open(rnode, "rb").read()
args[args.index(f"slot1={fw[1]}")] = f"slot1={rnode}"
subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
boot("9a", "MACPRINT")
s = Store(IMG)
d = json.loads(s.read("/slots.json"))
for x in d["slots"]:
    x.pop("bt")
s.write("/slots.json", json.dumps(d))
for pid, p in s.profiles().items():
    p.pop("bt")
    s.write(f"/profiles/{pid}/profile.json", json.dumps(p))
s.save()
log = boot("9b", "MACPRINT")
p = {q["slot"]: q for q in Store(IMG).profiles().values()}
check(p["slot1"]["family"] == "rnode" and p["slot1"]["bt"] == 1, "the RNode keeps the stock address and hash")
check(p["slot0"]["bt"] > 1 and address(log) == p["slot0"]["bt"], f"the other one runs with + {address(log)}")
check(number("slot1") == 1, "RNode image not patched")

print("\nOK" if not check.failed else f"\n{check.failed} FAILED")
sys.exit(bool(check.failed))
