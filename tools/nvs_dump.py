#!/usr/bin/env python3
"""List what is inside an ESP32 NVS partition image, and decode its BLE bonds.

    nvs_dump.py nvs.bin [more-nvs.bin ...] [--bonds] [--values]

Made for the MeshBoot shared-bond work: which namespace holds the bonds, what
the records contain, and how two profiles differ.

--bonds decodes the two formats MeshBoot has to keep in step:
  NimBLE (Meshtastic)    namespace 'nimble_bond', struct ble_store_value_sec
  Bluedroid (MeshCore)   namespace 'bt_config.conf', an INI-style config blob

Values are NOT printed by default, because NVS holds private keys: entries are
shown as type, byte length and a short hash, and addresses are masked. That is
enough to compare profiles. --values prints everything; don't paste that
output anywhere.

Give it the files that inspect_store.py --export wrote:
    profiles/<name> (<id>)/nvs.bin
"""
import hashlib, struct, sys

PAGE, HDR, BITMAP, ENTRY = 4096, 32, 32, 32
TYPES = {0x01: "u8", 0x11: "i8", 0x02: "u16", 0x12: "i16", 0x04: "u32", 0x14: "i32",
         0x08: "u64", 0x18: "i64", 0x21: "str", 0x41: "blob", 0x42: "blob_data",
         0x48: "blob_idx"}
SHOW_VALUES = False


def h(b):
    return b.hex() if SHOW_VALUES else hashlib.sha256(b).hexdigest()[:12]


def addr(b, sep=":"):
    """Bluetooth address, masked unless --values."""
    a = sep.join(f"{x:02x}" for x in b)
    return a if SHOW_VALUES else a[:8] + (sep + "xx") * 3


def entries(page):
    """Yield the written entries of one page, skipping the bytes of multi-entry values."""
    states = int.from_bytes(page[HDR:HDR + BITMAP], "little")
    i = 0
    while i < 126:
        if (states >> (2 * i)) & 3 != 2:  # 2 = written, 3 = empty, 0 = erased
            i += 1
            continue
        e = page[HDR + BITMAP + i * ENTRY:][:ENTRY]
        ns, typ, span, chunk = e[0], e[1], max(1, e[2]), e[3]
        key = e[8:24].split(b"\0")[0].decode("ascii", "replace")
        if typ == 0x48:  # blob index: no data of its own, just the total size
            size, data = struct.unpack_from("<I", e, 24)[0], e[24:32]
        elif typ in (0x21, 0x41, 0x42):  # length-prefixed data follows the entry
            size = struct.unpack_from("<H", e, 24)[0]
            data = page[HDR + BITMAP + (i + 1) * ENTRY:][:size]
        else:
            size, data = 8, e[24:32]
        yield ns, typ, key, size, data, chunk
        i += span


def read(path):
    """-> {namespace: {key: (type, size, data)}} for the written entries."""
    img = open(path, "rb").read()
    names, rows = {}, []
    for p in range(0, len(img), PAGE):
        page = img[p:p + PAGE]
        if len(page) < PAGE or struct.unpack_from("<I", page, 0)[0] == 0xFFFFFFFF:
            continue  # unused page
        for ns, typ, key, size, data, chunk in entries(page):
            if ns == 0 and typ == 0x01:  # namespace entry: key = name, value = index
                names[data[0]] = key
            elif typ != 0x48:  # the blob index only repeats what its chunks hold
                rows.append((ns, key, typ, size, data, chunk))
    out = {}
    for ns, key, typ, size, data, chunk in sorted(rows, key=lambda r: r[5]):
        e = out.setdefault(names.get(ns, f"?{ns}"), {})
        typ = TYPES.get(typ, hex(typ))
        prev = e.get(key)  # a large blob arrives as several chunks
        e[key] = (typ, size + (prev[1] if prev else 0), (prev[2] if prev else b"") + data)
    return out


# --- BLE bonds ---------------------------------------------------------------
#
# NimBLE: struct ble_store_value_sec, 80 bytes. The offsets follow the
# compiler's padding: rand_num is 8-byte aligned, an array can't share a byte
# with a bitfield, and the last three flags pack into byte 74 (checked against
# xtensa-esp32s3-elf-gcc). Addresses are stored least significant byte first.

def nimble_sec(b):
    if len(b) < 80:
        return None
    peer_type, peer = b[0], b[1:7][::-1]
    key_size, ediv = b[7], struct.unpack_from("<H", b, 8)[0]
    rand = struct.unpack_from("<Q", b, 16)[0]
    ltk, ltk_present = b[24:40], b[40] & 1
    irk, irk_present = b[41:57], b[57] & 1
    csrk, csrk_present = b[58:74], b[74] & 1
    flags = b[74] >> 1
    return (f"peer {addr(peer)} (type {peer_type})  key_size {key_size}  ediv {ediv}  "
            f"rand {rand:#x}\n                ltk {h(ltk) if ltk_present else '-'}  "
            f"irk {h(irk) if irk_present else '-'}  csrk {h(csrk) if csrk_present else '-'}  "
            f"authenticated {flags & 1}  sc {(flags >> 1) & 1}")


# Bluedroid: an INI-style config, sections keyed by peer address, binary values
# hex-encoded. The LE key structs are packed: PENC = ltk[16] rand[8] ediv:u16
# sec_level:u8 key_size:u8; PID = irk[16] addr_type:u8 static_addr[6];
# LENC = ltk[16] div:u16 key_size:u8 sec_level:u8.

def bluedroid(blob):
    out, section = [], None
    for line in blob.decode("utf-8", "replace").splitlines():
        line = line.strip()
        if line.startswith("["):
            section = line.strip("[]")
            shown = section
            if len(section) == 17 and section.count(":") == 5:
                shown = addr(bytes.fromhex(section.replace(":", "")))
            out.append(f"    section {shown}")
        elif "=" in line and section:
            key, _, val = (x.strip() for x in line.partition("="))
            try:
                raw = bytes.fromhex(val)
            except ValueError:
                out.append(f"      {key} = {val}")
                continue
            if key == "LE_KEY_PENC" and len(raw) >= 28:
                ediv, sec_level, key_size = struct.unpack_from("<HBB", raw, 24)
                out.append(f"      {key}  ltk {h(raw[:16])}  rand {h(raw[16:24])}  "
                           f"ediv {ediv}  sec_level {sec_level}  key_size {key_size}")
            elif key == "LE_KEY_PID" and len(raw) >= 23:
                out.append(f"      {key}   irk {h(raw[:16])}  addr_type {raw[16]}  "
                           f"static_addr {addr(raw[17:23])}")
            elif key == "LE_KEY_LENC" and len(raw) >= 20:
                div, key_size, sec_level = struct.unpack_from("<HBB", raw, 16)
                out.append(f"      {key}  ltk {h(raw[:16])}  div {div}  "
                           f"key_size {key_size}  sec_level {sec_level}")
            else:
                out.append(f"      {key} = {h(raw)} ({len(raw)} B)")
    return out


def bonds(ns):
    lines = []
    for key, (_, _, data) in sorted(ns.get("nimble_bond", {}).items()):
        if not key.startswith(("our_sec", "peer_sec")):
            continue
        d = nimble_sec(data)
        if d:
            lines.append(f"    {key:<11} {d}")
    if lines:
        lines.insert(0, "  NimBLE bonds:")
    cfg = ns.get("bt_config.conf", {}).get("bt_cfg_key0")
    if cfg:
        lines += ["  Bluedroid config:"] + bluedroid(cfg[2])
    return lines or ["  (no BLE bonds found)"]


def main(argv):
    global SHOW_VALUES
    SHOW_VALUES = "--values" in argv
    only_bonds = "--bonds" in argv
    paths = [a for a in argv if not a.startswith("--")]
    if not paths:
        print(__doc__)
        return 2
    for path in paths:
        ns = read(path)
        print(f"\n=== {path}")
        if not ns:
            print("  (empty or not an NVS partition)")
            continue
        if only_bonds:
            print("\n".join(bonds(ns)))
            continue
        for name, items in sorted(ns.items()):
            print(f"  namespace {name!r}: {len(items)} entries")
            for key, (typ, size, data) in sorted(items.items()):
                print(f"    {key:<18} {typ:<9} {size:>5} B  {h(data)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
