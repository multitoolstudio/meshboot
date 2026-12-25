#include "workspace.h"

#include <LittleFS.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include <algorithm>

#include "config.h"
#include "vendor/mblfs.h"

namespace ws {

static constexpr uint32_t SECTOR = 4096;  // flash erase unit (and LittleFS block)
static constexpr uint32_t PAGE = 256;     // snapshot unit (snapshots before 0.9.5: 4096)
static constexpr uint32_t MAX_PRISTINE = 4;

// A snapshot file: this header, a bitmap of which units are stored, then the
// stored units in order. Units not stored are erased (0xFF) on restore.
struct __attribute__((packed)) SnapHeader {
  char magic[4];          // "MBS1"
  uint32_t partSize;
  uint32_t unitSize;      // 256, or 4096 in older snapshots
  uint32_t units;         // partSize / unitSize
  uint32_t kept;          // units stored
  uint8_t sha[32];        // SHA-256 over (index, bytes) of each stored unit, then the bitmap
};

static size_t snapBytes(const SnapHeader& h) {
  return sizeof(h) + (h.units + 7) / 8 + (size_t)h.kept * h.unitSize;
}
static bool hasBit(const std::vector<uint8_t>& bm, uint32_t i) { return bm[i / 8] & (1u << (i % 8)); }
static void setBit(std::vector<uint8_t>& bm, uint32_t i) { bm[i / 8] |= (1u << (i % 8)); }

struct Pristine {
  const esp_partition_t* part;
  uint8_t* data;
};
static Pristine s_pristine[MAX_PRISTINE];
static uint32_t s_pristineCount = 0;

static uint8_t s_buf[SECTOR];
static uint8_t s_buf2[SECTOR];

static bool isErased(const uint8_t* b, size_t n) {
  const uint32_t* w = reinterpret_cast<const uint32_t*>(b);
  for (size_t i = 0; i < n / 4; i++)
    if (w[i] != 0xFFFFFFFFu) return false;
  return true;
}

static bool isSwappable(const esp_partition_t* p) {
  if (p->type != ESP_PARTITION_TYPE_DATA) return false;
  switch (p->subtype) {
    case ESP_PARTITION_SUBTYPE_DATA_OTA:
    case ESP_PARTITION_SUBTYPE_DATA_PHY:
    case ESP_PARTITION_SUBTYPE_DATA_COREDUMP:
    case ESP_PARTITION_SUBTYPE_DATA_NVS_KEYS:
    case ESP_PARTITION_SUBTYPE_DATA_EFUSE_EM:
      return false;
    default:
      break;
  }
  if (strcmp(p->label, STORE_LABEL) == 0) return false;
  if (strcmp(p->label, DRIVE_LABEL) == 0) return false;
  return true;
}

std::vector<const esp_partition_t*> partitions() {
  std::vector<const esp_partition_t*> out;
  esp_partition_iterator_t it =
      esp_partition_find(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it) {
    const esp_partition_t* p = esp_partition_get(it);
    if (isSwappable(p)) out.push_back(p);
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);
  return out;
}

String snapshotName(const esp_partition_t* p) { return String(p->label) + ".img"; }

// --- pristine NVS -----------------------------------------------------------

void capturePristineNvs() {
  esp_partition_iterator_t it =
      esp_partition_find(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, nullptr);
  while (it && s_pristineCount < MAX_PRISTINE) {
    const esp_partition_t* p = esp_partition_get(it);
    if (isSwappable(p) && p->size <= 256 * 1024) {
      uint8_t* buf = static_cast<uint8_t*>(malloc(p->size));
      if (buf && esp_partition_read(p, 0, buf, p->size) == ESP_OK) {
        s_pristine[s_pristineCount++] = {p, buf};
      } else {
        free(buf);
      }
    }
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);
}

void releasePristine() {
  for (uint32_t i = 0; i < s_pristineCount; i++) free(s_pristine[i].data);
  s_pristineCount = 0;
}

static const uint8_t* pristineFor(const esp_partition_t* p) {
  for (uint32_t i = 0; i < s_pristineCount; i++)
    if (s_pristine[i].part->address == p->address) return s_pristine[i].data;
  return nullptr;
}

// Read one sector of the partition as the firmware left it.
static bool readSector(const esp_partition_t* p, const uint8_t* pristine, uint32_t idx,
                       uint8_t* out) {
  uint32_t off = idx * SECTOR;
  uint32_t n = min<uint32_t>(SECTOR, p->size - off);
  if (n < SECTOR) memset(out, 0xFF, SECTOR);
  if (pristine) {
    memcpy(out, pristine + off, n);
    return true;
  }
  return esp_partition_read(p, off, out, n) == ESP_OK;
}

// --- which blocks to keep ---------------------------------------------------
//
// A LittleFS filesystem never overwrites in place: every change goes to a new
// block and the old one keeps its stale contents until reused. Saving every
// non-empty block would therefore slowly grow each snapshot towards the full
// partition size. If the partition holds LittleFS, ask LittleFS itself which
// blocks are live (MeshBoot's own read-only littlefs, see vendor/mblfs.h) and
// keep only those, after checking that the filesystem still reads back with
// the other blocks erased. Free blocks come back erased on restore, which
// LittleFS is fine with. SPIFFS has its own version of this, further down.
// Anything else (NVS, FAT...) keeps every non-empty page.

struct LfsCtx {
  const esp_partition_t* part;
  const uint8_t* pristine;
  const std::vector<uint8_t>* live;  // if set, other blocks read as erased
};

static int lfsRead(const struct lfs_config* c, lfs_block_t block, lfs_off_t off, void* buf,
                   lfs_size_t size) {
  const LfsCtx* x = static_cast<const LfsCtx*>(c->context);
  uint32_t addr = block * c->block_size + off;
  if (addr + size > x->part->size) return LFS_ERR_IO;
  if (x->live && !hasBit(*x->live, block)) {
    memset(buf, 0xFF, size);
    return 0;
  }
  if (x->pristine) {
    memcpy(buf, x->pristine + addr, size);
    return 0;
  }
  return esp_partition_read(x->part, addr, buf, size) == ESP_OK ? 0 : LFS_ERR_IO;
}
static int lfsNoWrite(const struct lfs_config*, lfs_block_t, lfs_off_t, const void*, lfs_size_t) {
  return LFS_ERR_IO;  // never called: the library is built read-only
}
static int lfsNoErase(const struct lfs_config*, lfs_block_t) { return LFS_ERR_IO; }
static int lfsSync(const struct lfs_config*) { return 0; }

static int markUsed(void* data, lfs_block_t block) {
  auto* bm = static_cast<std::vector<uint8_t>*>(data);
  if (block / 8 < bm->size()) setBit(*bm, block);
  return 0;
}

// Reads every file and directory; any error means the view is incomplete.
static int readAll(lfs_t* lfs, const String& dir) {
  lfs_dir_t d;
  int err = lfs_dir_open(lfs, &d, dir.c_str());
  if (err) return err;
  lfs_info* info = static_cast<lfs_info*>(malloc(sizeof(lfs_info)));
  if (!info) err = LFS_ERR_NOMEM;
  int r = 0;
  while (!err && (r = lfs_dir_read(lfs, &d, info)) > 0) {
    if (!strcmp(info->name, ".") || !strcmp(info->name, "..")) continue;
    String path = (dir == "/" ? "/" : dir + "/") + info->name;
    if (info->type == LFS_TYPE_DIR) {
      err = readAll(lfs, path);
      continue;
    }
    lfs_file_t f;
    err = lfs_file_open(lfs, &f, path.c_str(), LFS_O_RDONLY);
    if (err) break;
    lfs_ssize_t n;
    while ((n = lfs_file_read(lfs, &f, s_buf2, SECTOR)) > 0) {
    }
    if (n < 0) err = n;
    lfs_file_close(lfs, &f);
  }
  if (!err && r < 0) err = r;
  lfs_dir_close(lfs, &d);
  free(info);
  return err;
}

// Fills `live` with LittleFS's live blocks. Returns false if the partition
// doesn't hold a LittleFS that reads back completely from those blocks alone.
static bool littlefsUsed(const esp_partition_t* p, const uint8_t* pristine,
                         std::vector<uint8_t>& live) {
  // Cheap check first: the superblock name lives at offset 8 of block 0 or 1.
  char magic[8];
  bool found = false;
  for (uint32_t blk = 0; blk < 2 && !found; blk++) {
    if (pristine)
      memcpy(magic, pristine + blk * SECTOR + 8, 8);
    else if (esp_partition_read(p, blk * SECTOR + 8, magic, 8) != ESP_OK)
      return false;
    found = memcmp(magic, "littlefs", 8) == 0;
  }
  if (!found) return false;

  LfsCtx ctx{p, pristine, nullptr};
  lfs_config cfg{};
  cfg.context = &ctx;
  cfg.read = lfsRead;
  cfg.prog = lfsNoWrite;
  cfg.erase = lfsNoErase;
  cfg.sync = lfsSync;
  cfg.read_size = 128;       // esp_littlefs defaults (CONFIG_LITTLEFS_*)
  cfg.prog_size = 128;
  cfg.block_size = SECTOR;
  cfg.block_count = p->size / SECTOR;
  cfg.block_cycles = 512;
  cfg.cache_size = 512;
  cfg.lookahead_size = 128;
  // name_max/file_max/attr_max = 0: take whatever the filesystem recorded.

  lfs_t* lfs = static_cast<lfs_t*>(calloc(1, sizeof(lfs_t)));
  if (!lfs) return false;
  bool ok = false;
  if (lfs_mount(lfs, &cfg) == 0) {
    live.assign(live.size(), 0);
    ok = lfs_fs_traverse(lfs, markUsed, &live) == 0;
    lfs_unmount(lfs);
  }
  if (ok) {  // would a restore of just these blocks still read back?
    ctx.live = &live;
    ok = lfs_mount(lfs, &cfg) == 0;
    if (ok) {
      ok = readAll(lfs, "/") == 0;
      lfs_unmount(lfs);
    }
    if (!ok) log_w("%s: LittleFS check failed, saving every block", p->label);
  }
  free(lfs);
  return ok;
}

// SPIFFS (MeshCore) marks deleted pages in a block's lookup table and only
// erases the block when it needs the room, so on a node that rewrites its
// files the partition fills up with dead pages until nearly all 1.5 MB are
// non-empty. SPIFFS never reads a page its lookup table calls deleted, so
// their contents needn't be saved; and a block with no live page at all is
// saved as its own garbage collector would leave it, erased.
//
// Geometry is the one ESP-IDF's spiffs component always uses: 4 KB blocks of
// 16 pages. Page 0 is the lookup table: a uint16 per page 1..15 (0 = deleted,
// 0xFFFF = free, else the object it belongs to), with a magic number and the
// block's erase count in the last 4 bytes.

static bool spiffsBlock(const uint8_t* page0, uint32_t block, uint32_t blocks) {
  uint16_t magic;
  memcpy(&magic, page0 + PAGE - 4, 2);
  return magic == (uint16_t)(0x20140529u ^ PAGE ^ (blocks - block));
}

// Like SPIFFS itself, accept one block without the magic: a reset can hit in
// the middle of an erase. That block is saved exactly as it is.
static bool isSpiffs(const esp_partition_t* p, const uint8_t* pristine) {
  const uint32_t blocks = p->size / SECTOR;
  uint32_t bad = 0;
  for (uint32_t b = 0; b < blocks; b++) {
    if (pristine)
      memcpy(s_buf2, pristine + b * SECTOR, PAGE);
    else if (esp_partition_read(p, b * SECTOR, s_buf2, PAGE) != ESP_OK)
      return false;
    if (!spiffsBlock(s_buf2, b, blocks) && ++bad > 1) return false;
  }
  return blocks > 1;
}

static void dropDeadPages(uint8_t* blk) {
  const uint32_t files = SECTOR / PAGE - 1;
  uint16_t lut[files];
  memcpy(lut, blk, sizeof(lut));
  bool anyLive = false;
  for (uint16_t id : lut) anyLive |= id != 0 && id != 0xFFFF;
  if (!anyLive) {
    memset(blk, 0xFF, sizeof(lut));
    memset(blk + PAGE, 0xFF, SECTOR - PAGE);
    return;
  }
  for (uint32_t i = 0; i < files; i++)
    if (lut[i] == 0) memset(blk + (i + 1) * PAGE, 0xFF, PAGE);
}

// --- save -------------------------------------------------------------------

static String s_lastError;
String lastError() { return s_lastError; }

static void hashUnit(mbedtls_sha256_context* sha, uint32_t idx, const uint8_t* data, uint32_t n) {
  mbedtls_sha256_update(sha, reinterpret_cast<const uint8_t*>(&idx), sizeof(idx));
  mbedtls_sha256_update(sha, data, n);
}

bool save(const esp_partition_t* p, const String& path, const Progress& cb) {
  s_lastError = "";
  const uint8_t* pristine = pristineFor(p);
  const uint32_t sectors = p->size / SECTOR;
  const uint32_t per = SECTOR / PAGE;

  std::vector<uint8_t> live((sectors + 7) / 8, 0);
  const bool isLfs = littlefsUsed(p, pristine, live);
  const bool spiffs = !isLfs && isSpiffs(p, pristine);
  // One sector as it will be stored; both passes must see the same bytes.
  auto loadSector = [&](uint32_t s) {
    if (!readSector(p, pristine, s, s_buf)) return false;
    if (spiffs && spiffsBlock(s_buf, s, sectors)) dropDeadPages(s_buf);
    return true;
  };

  SnapHeader h{};
  memcpy(h.magic, "MBS1", 4);
  h.partSize = p->size;
  h.unitSize = PAGE;
  h.units = p->size / PAGE;
  const uint32_t bitmapLen = (h.units + 7) / 8;
  std::vector<uint8_t> bitmap(bitmapLen, 0);

  // Pass 1: pick pages and hash exactly what will be stored, so "unchanged"
  // means "same snapshot".
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  for (uint32_t s = 0; s < sectors; s++) {
    if (isLfs && !hasBit(live, s)) continue;
    if (!loadSector(s)) {
      mbedtls_sha256_free(&sha);
      s_lastError = "flash read error";
      return false;
    }
    for (uint32_t k = 0; k < per; k++) {
      if (isErased(s_buf + k * PAGE, PAGE)) continue;
      setBit(bitmap, s * per + k);
      h.kept++;
      hashUnit(&sha, s * per + k, s_buf + k * PAGE, PAGE);
    }
    if (cb && (s % 16 == 0)) cb(s * 50 / sectors);
  }
  mbedtls_sha256_update(&sha, bitmap.data(), bitmapLen);
  mbedtls_sha256_finish(&sha, h.sha);
  mbedtls_sha256_free(&sha);

  // Unchanged since the last save, and that save complete? Nothing to write.
  size_t oldSize = 0;
  if (LittleFS.exists(path)) {
    File f = LittleFS.open(path, "r");
    SnapHeader old{};
    if (f) {
      oldSize = f.size();
      bool same = f.read(reinterpret_cast<uint8_t*>(&old), sizeof(old)) == sizeof(old) &&
                  memcmp(old.magic, "MBS1", 4) == 0 && old.partSize == h.partSize &&
                  old.unitSize == h.unitSize && memcmp(old.sha, h.sha, 32) == 0 &&
                  oldSize == snapBytes(old);
      f.close();
      if (same) {
        if (cb) cb(100);
        return true;
      }
    }
  }

  // Room check. The old snapshot is replaced, not kept alongside: the
  // workspace still holds this data until the save succeeds (the launcher
  // won't load another profile over unsaved data), so no temp copy is needed.
  // Keep some space free for the small metadata files.
  const size_t need = snapBytes(h);
  const size_t reserve = 64 * 1024;
  const size_t freeNow = LittleFS.totalBytes() - LittleFS.usedBytes();
  log_w("save %s (%s): %u KB, store has %u KB free + %u KB old copy", p->label,
        isLfs ? "LittleFS" : spiffs ? "SPIFFS" : "raw", (unsigned)(need / 1024),
        (unsigned)(freeNow / 1024), (unsigned)(oldSize / 1024));
  if (need + reserve > freeNow + oldSize) {
    s_lastError = "storage full";
    return false;
  }

  LittleFS.remove(path);
  File f = LittleFS.open(path, "w", true);
  if (!f) {
    s_lastError = "can't create file";
    return false;
  }
  // Strictly front to back. Going back to patch the header would make LittleFS
  // copy the whole file to new blocks while the first copy still counts as
  // used, so the save would need twice the room checked for above. Nothing is
  // lost by writing the final header first: LittleFS only commits the file
  // when it is closed, and the size and SHA-256 are checked before any use.
  bool ok = f.write(reinterpret_cast<uint8_t*>(&h), sizeof(h)) == sizeof(h) &&
            f.write(bitmap.data(), bitmapLen) == bitmapLen;
  for (uint32_t s = 0; ok && s < sectors; s++) {
    bool any = false;
    for (uint32_t k = 0; k < per; k++) any |= hasBit(bitmap, s * per + k);
    if (!any) continue;
    if (!(ok = loadSector(s))) break;
    size_t n = 0;  // stored pages, packed to the front of the buffer
    for (uint32_t k = 0; k < per; k++) {
      if (!hasBit(bitmap, s * per + k)) continue;
      memmove(s_buf + n, s_buf + k * PAGE, PAGE);
      n += PAGE;
    }
    ok = f.write(s_buf, n) == n;
    if (cb && (s % 16 == 0)) cb(50 + s * 50 / sectors);
  }
  f.close();
  if (ok) {
    File chk = LittleFS.open(path, "r");
    ok = chk && chk.size() == need;
    if (chk) chk.close();
  }
  if (!ok) {
    LittleFS.remove(path);  // a partial snapshot must never be restored
    s_lastError = "write failed";
    log_w("save %s failed: store has %u of %u KB used", p->label,
          (unsigned)(LittleFS.usedBytes() / 1024), (unsigned)(LittleFS.totalBytes() / 1024));
    return false;
  }
  if (cb) cb(100);
  return true;
}

// --- restore ----------------------------------------------------------------

static bool writeSectorIfDifferent(const esp_partition_t* p, uint32_t idx, const uint8_t* want) {
  uint32_t off = idx * SECTOR;
  if (esp_partition_read(p, off, s_buf2, SECTOR) != ESP_OK) return false;
  if (want == nullptr) {  // want erased
    if (isErased(s_buf2, SECTOR)) return true;
    return esp_partition_erase_range(p, off, SECTOR) == ESP_OK;
  }
  if (memcmp(s_buf2, want, SECTOR) == 0) return true;
  if (esp_partition_erase_range(p, off, SECTOR) != ESP_OK) return false;
  return esp_partition_write(p, off, want, SECTOR) == ESP_OK;
}

bool restore(const esp_partition_t* p, const String& path, bool mustExist, const Progress& cb) {
  s_lastError = "";
  const uint32_t sectors = p->size / SECTOR;
  const bool have = path.length() && LittleFS.exists(path);
  if (!have && mustExist) {
    s_lastError = "its saved data is missing";
    return false;
  }

  File f;
  SnapHeader h{};
  std::vector<uint8_t> bitmap;
  uint32_t per = 1;
  if (have) {
    f = LittleFS.open(path, "r");
    bool valid = f && f.read(reinterpret_cast<uint8_t*>(&h), sizeof(h)) == sizeof(h) &&
                 memcmp(h.magic, "MBS1", 4) == 0 && h.partSize == p->size &&
                 (h.unitSize == PAGE || h.unitSize == SECTOR) && h.units == p->size / h.unitSize &&
                 f.size() == snapBytes(h);
    if (valid) {
      bitmap.resize((h.units + 7) / 8);
      valid = f.read(bitmap.data(), bitmap.size()) == bitmap.size();
    }
    // Check the whole snapshot before the partition is touched.
    if (valid) {
      mbedtls_sha256_context sha;
      mbedtls_sha256_init(&sha);
      mbedtls_sha256_starts(&sha, 0);
      uint32_t kept = 0;
      for (uint32_t u = 0; valid && u < h.units; u++) {
        if (!hasBit(bitmap, u)) continue;
        valid = f.read(s_buf, h.unitSize) == h.unitSize;
        hashUnit(&sha, u, s_buf, h.unitSize);
        kept++;
        if (cb && (u % 256 == 0)) cb(u * 40 / h.units);
      }
      mbedtls_sha256_update(&sha, bitmap.data(), bitmap.size());
      uint8_t digest[32];
      mbedtls_sha256_finish(&sha, digest);
      mbedtls_sha256_free(&sha);
      valid = valid && kept == h.kept && memcmp(digest, h.sha, 32) == 0;
    }
    if (!valid) {
      if (f) f.close();
      s_lastError = "its saved data is damaged or from a different partition layout";
      return false;
    }
    f.seek(sizeof(h) + bitmap.size());
    per = SECTOR / h.unitSize;
  }

  bool ok = true;
  for (uint32_t s = 0; ok && s < sectors; s++) {
    bool any = false;
    memset(s_buf, 0xFF, SECTOR);
    for (uint32_t k = 0; have && ok && k < per; k++) {
      if (!hasBit(bitmap, s * per + k)) continue;
      any = true;
      ok = f.read(s_buf + k * h.unitSize, h.unitSize) == h.unitSize;
    }
    ok = ok && writeSectorIfDifferent(p, s, any ? s_buf : nullptr);
    if (cb && (s % 16 == 0)) cb(40 + s * 60 / sectors);
  }
  if (f) f.close();
  if (!ok) s_lastError = "flash write failed";
  if (cb) cb(100);
  return ok;
}

}  // namespace ws

// Runs before app_main()/initArduino(), i.e. before the Arduino core calls
// nvs_flash_init() on the shared NVS partition (which may repair or even
// erase pages). This keeps the firmware's NVS byte-for-byte as it left it.
__attribute__((constructor(200))) static void meshboot_capture_nvs() { ws::capturePristineNvs(); }
