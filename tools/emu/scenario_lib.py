"""Test harness: run MeshBoot images in QEMU and poke at lstore between runs."""
import json, os, re, struct, subprocess, sys, time, hashlib
try:
    from littlefs import LittleFS
except ImportError:
    raise SystemExit("This needs littlefs-python: pip install --user littlefs-python\n"
                     "(or in a venv: python3 -m venv ~/.venv/meshboot && "
                     "~/.venv/meshboot/bin/pip install littlefs-python)")

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_image import csv_of, layout  # noqa
from inspect_store import spiffs_reduce, unsparse, lfs_files

__all__ = ["PARTS", "QEMU", "Store", "check", "legacy", "lfs_files", "otadata_target", "part",
           "put_part", "run", "spiffs_reduce", "unsparse"]

PARTS = layout(csv_of(os.environ.get("LAYOUT", "tbeam1w")))  # LAYOUT=bigdata tests another one
QEMU = os.environ.get("QEMU", "qemu-system-xtensa")


def part(img, name):
    off, size = PARTS[name]
    return bytes(open(img, "rb").read()[off:off + size])


def put_part(img, name, data):
    off, size = PARTS[name]
    assert len(data) <= size
    with open(img, "r+b") as f:
        f.seek(off)
        f.write(data + b"\xff" * (size - len(data)))


def run(img, log, secs=280, restarts=2, until=None):
    """Boot until the chip has reset `restarts`-1 times after power-on (i.e. the
    launcher handed over to a firmware), or `secs` elapse.

    otadata is blanked first: Espressif's QEMU (9.2.2-20260417) segfaults when
    the launcher's first act, pointing otadata back at itself, erases it. A
    power-on always starts the launcher anyway (MeshBoot bootloader)."""
    open(log, "wb").close()  # a stale log from an earlier run would end this one at once
    run.last_target = otadata_target(img)
    put_part(img, "otadata", b"")
    p = subprocess.Popen([QEMU, "-nographic", "-monitor", "none", "-machine", "esp32s3", "-m", "8M",
                          "-drive", f"file={img},if=mtd,format=raw", "-serial", "file:" + log],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.time()
    why = "timeout"
    while time.time() - t0 < secs:
        time.sleep(0.1)
        txt = open(log, "rb").read().decode("latin1") if os.path.exists(log) else ""
        if len(re.findall(r"rst:0x", txt)) >= restarts:  # stop before the firmware runs
            why = "restart"
            break
        if until and until in txt:
            why = "until"
            break
        if "SELFTEST done" in txt:
            why = "selftest"
            break
        if p.poll() is not None:
            why = "exited"
            break
    p.terminate()
    p.wait()
    txt = open(log, "rb").read().decode("latin1")
    return why, txt, time.time() - t0


class Store:
    """lstore of an image, mounted with littlefs-python (esp_littlefs geometry)."""

    def __init__(self, img):
        self.img = img
        off, size = PARTS["lstore"]
        self.buf = bytearray(open(img, "rb").read()[off:off + size])
        self.fs = LittleFS(block_size=4096, block_count=size // 4096, read_size=128,
                           prog_size=128, cache_size=512, lookahead_size=128, mount=False)
        self.fs.context.buffer = self.buf
        self.fs.mount()

    def read(self, p, mode="r"):
        with self.fs.open(p, mode) as f:
            return f.read()

    def write(self, p, data):
        with self.fs.open(p, "wb" if isinstance(data, bytes) else "w") as f:
            f.write(data)

    def exists(self, p):
        try:
            self.fs.stat(p)
            return True
        except Exception:
            return False

    def state(self):
        return json.loads(self.read("/state.json"))

    def set_state(self, **kw):
        s = self.state()
        s.update(kw)
        self.write("/state.json", json.dumps(s))

    def profiles(self):
        out = {}
        for pid in self.fs.listdir("/profiles"):
            out[pid] = json.loads(self.read(f"/profiles/{pid}/profile.json"))
        return out

    def by_name(self, prefix):
        return next(p for p in self.profiles().values() if p["name"].startswith(prefix))

    def snap(self, pid, part):
        return self.read(f"/profiles/{pid}/{part}.img", "rb")

    def save(self):
        self.fs.unmount()
        off, _ = PARTS["lstore"]
        with open(self.img, "r+b") as f:
            f.seek(off)
            f.write(self.buf)


def legacy(blob):
    """Re-encode a 256-unit snapshot the way 0.9.4 wrote them (4096-byte units)."""
    full, _, _ = unsparse(blob)
    n = len(full) // 4096
    bm = bytearray((n + 7) // 8)
    body, h, kept = b"", hashlib.sha256(), 0
    for i in range(n):
        s = full[i * 4096:(i + 1) * 4096]
        if s == b"\xff" * 4096:
            continue
        bm[i // 8] |= 1 << (i % 8)
        h.update(struct.pack("<I", i) + s)
        body += s
        kept += 1
    h.update(bytes(bm))
    return struct.pack("<4sIIII", b"MBS1", len(full), 4096, n, kept) + h.digest() + bytes(bm) + body


def otadata_target(img):
    d = part(img, "otadata")
    seqs = [struct.unpack_from("<I", d, o)[0] for o in (0, 0x1000)]
    seqs = [s for s in seqs if s != 0xFFFFFFFF]
    if not seqs:
        return "factory"
    return f"slot{(max(seqs) - 1) % 3}"


def check(cond, msg):
    print(("  PASS " if cond else "  FAIL ") + msg)
    if not cond:
        check.failed += 1


check.failed = 0
