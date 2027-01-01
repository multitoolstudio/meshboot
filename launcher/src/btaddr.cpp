#include "btaddr.h"

#include <LittleFS.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include <vector>

#include "installer.h"
#include "launcher.h"
#include "ui.h"

namespace btaddr {

static constexpr uint32_t SECTOR = 4096;
static const char* kJournal = "/bt.journal";

// esp_read_mac(), case ESP_MAC_BT, on the ESP32-S3:
//   movi.n a12,6 / addi.n a11,a1,10 / mov.n a10,a2 / l32r a8,memcpy / callx8 a8
//   l8ui a3,a2,5 / addi.n a3,a3,N / s8i a3,a2,5 / j ...
// The address of memcpy differs between images; N is the high half of its byte.
static const uint8_t kCode[PATTERN] = {0x0C, 0x6C, 0xAB, 0xB1, 0xAD, 0x02, 0x81, 0,    0,    0xE0, 0x08,
                                       0x00, 0x32, 0x02, 0x05, 0x0B, 0x33, 0x32, 0x42, 0x05, 0xC6};
static constexpr int ADDRESS = 7;   // two bytes that differ
static constexpr int CONSTANT = 15;

static uint8_t instruction(uint8_t number) { return number << 4 | 0x0B; }

int find(const uint8_t* buf, size_t len, size_t from) {
  for (size_t i = from; i + PATTERN <= len; i++) {
    const uint8_t* b = buf + i;
    if (b[0] != kCode[0] || memcmp(b, kCode, ADDRESS)) continue;
    if (memcmp(b + ADDRESS + 2, kCode + ADDRESS + 2, CONSTANT - ADDRESS - 2)) continue;
    if (memcmp(b + CONSTANT + 1, kCode + CONSTANT + 1, PATTERN - CONSTANT - 1)) continue;
    if ((b[CONSTANT] & 0x0F) != 0x0B || b[CONSTANT] >> 4 == 0) continue;
    return i + CONSTANT;
  }
  return -1;
}

// ---------------------------------------------------------------------------

// The image as it would be with `number`. An ESP32 image ends in a byte that
// is the XOR of all its data, and a SHA-256 of everything before that.
struct Version {
  uint32_t code, checksum, digestAt;  // offsets
  uint8_t codeByte, checksumByte;
  uint8_t digest[32];  // the image's own, at digestAt
  uint8_t sha[32];     // of the whole file
};

static bool version(ImageSource& src, uint32_t offset, uint32_t length, uint32_t code, uint8_t number,
                    Version& v) {
  if (length < 64 || code >= length - 33) return false;
  v.code = code;
  v.digestAt = length - 32;
  v.checksum = v.digestAt - 1;
  uint8_t nowCode, nowSum;
  if (!src.read(offset + code, &nowCode, 1) || !src.read(offset + v.checksum, &nowSum, 1)) return false;
  v.codeByte = instruction(number);
  v.checksumByte = nowSum ^ nowCode ^ v.codeByte;

  std::vector<uint8_t> buf(SECTOR);
  mbedtls_sha256_context all, own;
  mbedtls_sha256_init(&all);
  mbedtls_sha256_init(&own);
  mbedtls_sha256_starts(&all, 0);
  bool ok = true;
  for (uint32_t at = 0; at < v.digestAt && ok;) {
    const uint32_t n = min<uint32_t>(SECTOR, v.digestAt - at);
    ok = src.read(offset + at, buf.data(), n);
    if (v.code >= at && v.code < at + n) buf[v.code - at] = v.codeByte;
    if (v.checksum >= at && v.checksum < at + n) buf[v.checksum - at] = v.checksumByte;
    mbedtls_sha256_update(&all, buf.data(), n);
    at += n;
    if (at % (256 * 1024) < SECTOR) vTaskDelay(1);
  }
  mbedtls_sha256_clone(&own, &all);
  mbedtls_sha256_finish(&own, v.digest);
  mbedtls_sha256_update(&all, v.digest, sizeof(v.digest));
  mbedtls_sha256_finish(&all, v.sha);
  mbedtls_sha256_free(&own);
  mbedtls_sha256_free(&all);
  return ok;
}

String stockSha(ImageSource& src, uint32_t offset, uint32_t length, int32_t bt) {
  Version v;
  if (bt <= 0 || !version(src, offset, length, bt, STOCK, v)) return "";
  String s;
  for (uint8_t b : v.sha) {
    char h[3];
    snprintf(h, sizeof(h), "%02x", b);
    s += h;
  }
  return s;
}

String stockSha(const FwInfo& fw) {
  const esp_partition_t* part = store::slotPartition(fw.slot);
  if (fw.bt <= 0) return installer::shaOfPartition(part, fw.length);
  if (!part || fw.length > part->size) return "";
  PartitionSource src(part);
  return stockSha(src, 0, fw.length, fw.bt);
}

// ---------------------------------------------------------------------------
// Changing a byte means erasing its 4 KB sector. The new contents of the two
// or three sectors go into a file first, so that a power cut costs nothing.
//   "MBJ1", slot label[16], number of sectors, then per sector its offset and
//   4096 bytes, then a SHA-256 of all that

struct Journal {
  char magic[4];
  char slot[16];
  uint32_t count;
};

static void sha(const std::vector<uint8_t>& d, size_t n, uint8_t* out) { mbedtls_sha256(d.data(), n, out, 0); }

static bool writeSectors(const esp_partition_t* part, const std::vector<uint8_t>& j) {
  Journal h;
  memcpy(&h, j.data(), sizeof(h));
  std::vector<uint8_t> back(SECTOR);
  for (uint32_t i = 0; i < h.count; i++) {
    const uint8_t* rec = j.data() + sizeof(h) + i * (4 + SECTOR);
    uint32_t off;
    memcpy(&off, rec, 4);
    if (off % SECTOR || off + SECTOR > part->size) return false;
    if (esp_partition_read(part, off, back.data(), SECTOR) == ESP_OK && !memcmp(back.data(), rec + 4, SECTOR))
      continue;  // recover(): this one had been done
    if (esp_partition_erase_range(part, off, SECTOR) != ESP_OK ||
        esp_partition_write(part, off, rec + 4, SECTOR) != ESP_OK ||
        esp_partition_read(part, off, back.data(), SECTOR) != ESP_OK || memcmp(back.data(), rec + 4, SECTOR))
      return false;
  }
  return true;
}

void recover() {
  if (!LittleFS.exists(kJournal)) return;
  std::vector<uint8_t> j;
  File f = LittleFS.open(kJournal, "r");
  if (f && f.size() > sizeof(Journal) + 32 && f.size() < 5 * SECTOR) {
    j.resize(f.size());
    if (f.read(j.data(), j.size()) != j.size()) j.clear();
  }
  if (f) f.close();
  bool done = j.empty();  // unreadable: reconcileSlots() says what is wrong
  if (!done) {
    Journal h;
    memcpy(&h, j.data(), sizeof(h));
    h.slot[sizeof(h.slot) - 1] = 0;
    uint8_t d[32];
    sha(j, j.size() - 32, d);
    const esp_partition_t* part = store::slotPartition(h.slot);
    const bool good = !memcmp(h.magic, "MBJ1", 4) && h.count <= 3 &&
                      j.size() == sizeof(h) + h.count * (4 + SECTOR) + 32 && !memcmp(d, j.data() + j.size() - 32, 32);
    done = !good || !part || writeSectors(part, j);
    log_w("bluetooth address of %s: %s", h.slot, good && done ? "finished" : "not finished");
  }
  if (done) LittleFS.remove(kJournal);
}

bool apply(const FwInfo& fw, uint8_t number, String& err) {
  if (fw.bt <= 0 || !number || number > MAX_NUMBER) return true;
  const esp_partition_t* part = store::slotPartition(fw.slot);
  uint8_t now;
  if (!part || fw.length > part->size || esp_partition_read(part, fw.bt, &now, 1) != ESP_OK ||
      (now & 0x0F) != 0x0B) {
    err = "the firmware can't be read";
    return false;
  }
  if (now == instruction(number)) return true;

  launcher::mark("bluetooth address");
  PartitionSource src(part);
  Version v;
  if (!version(src, 0, fw.length, fw.bt, number, v)) {
    err = "the firmware can't be read";
    return false;
  }
  std::vector<uint32_t> sectors;
  for (uint32_t at : {v.code, v.checksum, v.digestAt + 31}) {
    const uint32_t s = at / SECTOR * SECTOR;
    if (sectors.empty() || sectors.back() != s) sectors.push_back(s);
  }

  Journal h = {{'M', 'B', 'J', '1'}, {}, (uint32_t)sectors.size()};
  strlcpy(h.slot, fw.slot.c_str(), sizeof(h.slot));
  std::vector<uint8_t> j(sizeof(h) + sectors.size() * (4 + SECTOR) + 32);
  memcpy(j.data(), &h, sizeof(h));
  for (size_t i = 0; i < sectors.size(); i++) {
    const uint32_t s = sectors[i];
    uint8_t* rec = j.data() + sizeof(h) + i * (4 + SECTOR);
    memcpy(rec, &s, 4);
    if (esp_partition_read(part, s, rec + 4, SECTOR) != ESP_OK) {
      err = "the firmware can't be read";
      return false;
    }
    auto put = [&](uint32_t at, uint8_t b) {
      if (at >= s && at < s + SECTOR) rec[4 + at - s] = b;
    };
    put(v.code, v.codeByte);
    put(v.checksum, v.checksumByte);
    for (int k = 0; k < 32; k++) put(v.digestAt + k, v.digest[k]);
  }
  sha(j, j.size() - 32, j.data() + j.size() - 32);

  File f = LittleFS.open(String(kJournal) + ".tmp", "w");
  size_t n = f ? f.write(j.data(), j.size()) : 0;
  if (f) f.close();
  f = LittleFS.open(String(kJournal) + ".tmp", "r");  // a full store shows as a short file
  const bool whole = n == j.size() && f && f.size() == n;
  if (f) f.close();
  if (!whole || !LittleFS.rename(String(kJournal) + ".tmp", kJournal)) {
    LittleFS.remove(String(kJournal) + ".tmp");
    err = "the profile storage is full";
    return false;
  }
  if (!writeSectors(part, j)) {
    err = "flash write failed";
    return false;  // the journal stays, for the next start
  }
  LittleFS.remove(kJournal);
  log_w("bluetooth address of %s: number %u", fw.slot.c_str(), number);
  return true;
}

// ---------------------------------------------------------------------------

static bool taken(uint8_t number, const Profile& except) {
  for (auto& p : store::profiles())
    if (p.id != except.id && p.bt == number) return true;
  return false;
}

// Numbers go round, so that a new profile doesn't get the address of one that
// was just deleted and that the phone may still know.
void assign(Profile& p) {
  FwInfo* fw = store::slotInfo(p.slot);
  if (p.bt || !fw || fw->bt <= 0) return;
  LauncherState& st = store::state();
  for (int i = 0; i < MAX_NUMBER - 1; i++) {
    const uint8_t n = 2 + (st.btNext + i) % (MAX_NUMBER - 1);
    if (taken(n, p)) continue;
    p.bt = n;
    st.btNext = n - 1;
    store::saveState();
    return;
  }
  if (!taken(STOCK, p)) p.bt = STOCK;  // else it has to share the stock address
}

uint8_t numberOf(const Profile& p) { return p.bt ? p.bt : STOCK; }

void migrate() {
  bool old = false;
  for (auto& s : store::slots()) {
    if (s.bt != NOT_LOOKED) continue;
    const esp_partition_t* part = store::slotPartition(s.slot);
    if (!part) continue;
    old = true;
    PartitionSource src(part);
    ImageInfo info;
    ui::progress("MeshBoot", "Looking for Bluetooth", 0);
    s.bt = installer::inspect(src, info) && info.sha == s.sha ? info.bt : NO_BLUETOOTH;
  }
  if (!old) return;
  // An RNode has approved its firmware with the stock number, so it stays. So
  // does the profile in use, whose pairing then goes on working.
  const String loaded = store::state().loaded;
  auto hasBt = [](const Profile& p) {
    FwInfo* fw = store::slotInfo(p.slot);
    return !p.bt && fw && fw->bt > 0;
  };
  for (auto& p : store::profiles())
    if (p.family == "rnode" && hasBt(p)) p.bt = STOCK;
  for (auto& p : store::profiles())
    if (p.id == loaded && hasBt(p) && !taken(STOCK, p)) p.bt = STOCK;
  for (auto& p : store::profiles()) {
    assign(p);
    store::saveProfile(p);
  }
  store::saveSlots();  // last: until then the next start does this again
}

}  // namespace btaddr
