#include "installer.h"

#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "board.h"
#include "btaddr.h"
#include "config.h"
#include "launcher.h"
#include "store.h"

namespace installer {

static constexpr uint32_t CHUNK = 4096;
static constexpr uint32_t APP_DESC_MAGIC = 0xABCD5432;
static constexpr uint16_t CHIP_ID_ESP32S3 = 9;
static uint8_t s_chunk[CHUNK + 64];

// ---------------------------------------------------------------------------
// Firmware families. Each is recognised by weighted, case-insensitive token
// counts in the image. Meshtastic images mention their name dozens of times;
// MeshCore and RNode builds only a couple of times, so their tokens weigh
// more. Add a row here to teach the launcher a new family (and mirror it in
// tools/meshboot_inspect.py).
// ---------------------------------------------------------------------------
struct Token {
  const char* text;
  int weight;
};
struct Family {
  const char* id;
  Token tokens[3];
};
static const Family kFamilies[] = {
    {"meshtastic", {{"meshtastic", 1}, {nullptr, 0}, {nullptr, 0}}},
    {"meshcore", {{"meshcore", 3}, {nullptr, 0}, {nullptr, 0}}},
    {"rnode", {{"rnode", 3}, {"reticulum", 3}, {nullptr, 0}}},
};
static constexpr int kFamilyCount = sizeof(kFamilies) / sizeof(kFamilies[0]);
static constexpr int kMinScore = 3;   // best family needs at least this
static constexpr int kMinRatio = 3;   // ...and this many times the runner-up

static String hex(const uint8_t* b, size_t n) {
  static const char* d = "0123456789abcdef";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) {
    s += d[b[i] >> 4];
    s += d[b[i] & 15];
  }
  return s;
}

static String cstr(const uint8_t* p, size_t max) {
  String s;
  for (size_t i = 0; i < max && p[i]; i++)
    if (p[i] >= 32 && p[i] < 127) s += (char)p[i];
  return s;
}

static uint32_t rd32(const uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool looksLikeApp(ImageSource& src, uint32_t off, uint8_t* hdr /*256*/) {
  if (off + 256 > src.size()) return false;
  if (!src.read(off, hdr, 256)) return false;
  return hdr[0] == 0xE9 && rd32(hdr + 32) == APP_DESC_MAGIC;
}

// Count case-insensitive occurrences of `tok` in `buf`, ignoring matches that
// lie entirely in the first `carry` bytes (already counted last chunk).
static int countToken(const uint8_t* buf, size_t len, size_t carry, const char* tok) {
  size_t tl = strlen(tok);
  int n = 0;
  if (len < tl) return 0;
  for (size_t i = 0; i + tl <= len; i++) {
    if (i + tl <= carry) continue;
    if (buf[i] != (uint8_t)tok[0]) continue;
    if (memcmp(buf + i, tok, tl) == 0) n++;
  }
  return n;
}

bool inspect(ImageSource& src, ImageInfo& info, const Progress& cb) {
  info = ImageInfo();
  uint8_t hdr[256];
  const uint32_t total = src.size();
  if (total < 1024) {
    info.error = "File is too small to be firmware.";
    return false;
  }

  if (looksLikeApp(src, 0, hdr)) {
    info.offset = 0;
  } else {
    // Merged/factory image? Look for a partition table at 0x8000 and take
    // the lowest-addressed app partition.
    // Take the lowest-addressed app partition that actually contains an app
    // (tools don't agree on whether that's "factory" or "ota_0").
    uint8_t tbl[32];
    std::vector<uint32_t> apps;
    for (uint32_t e = 0; e < 96 && 0x8000 + e * 32 + 32 <= total; e++) {
      if (!src.read(0x8000 + e * 32, tbl, 32)) break;
      if (tbl[0] != 0xAA || tbl[1] != 0x50) break;
      if (tbl[2] == 0x00 /* app */) apps.push_back(rd32(tbl + 4));
    }
    std::sort(apps.begin(), apps.end());
    uint32_t found = UINT32_MAX;
    for (uint32_t off : apps) {
      if (looksLikeApp(src, off, hdr)) {
        found = off;
        break;
      }
    }
    if (found != UINT32_MAX) {
      info.offset = found;
      info.merged = true;
    } else {
      info.error = "Not an ESP32 firmware image (.bin). If you downloaded a .zip or .uf2, "
                   "use the ESP32-S3 .bin inside it.";
      return false;
    }
  }

  uint16_t chip = hdr[12] | (hdr[13] << 8);
  if (chip != CHIP_ID_ESP32S3) {
    info.error = String("This firmware is built for a different chip (not ESP32-S3). "
                        "Download the ") + board::name() + " build.";
    return false;
  }
  info.flashMode = hdr[2];

  // Walk the segment headers to get the exact image length.
  uint32_t segs = hdr[1];
  if (segs == 0 || segs > 16) {
    info.error = "Firmware image header is damaged.";
    return false;
  }
  uint32_t pos = 24;
  for (uint32_t i = 0; i < segs; i++) {
    uint8_t sh[8];
    if (!src.read(info.offset + pos, sh, 8)) {
      info.error = "Could not read firmware file.";
      return false;
    }
    pos += 8 + rd32(sh + 4);
    if (info.offset + pos > total) {
      info.error = "Firmware file is truncated. Download it again.";
      return false;
    }
  }
  pos = (pos | 15) + 1;           // checksum byte, 16-byte aligned
  if (hdr[23] == 1) pos += 32;    // appended SHA-256
  if (info.offset + pos > total) {
    info.error = "Firmware file is truncated. Download it again.";
    return false;
  }
  info.length = pos;

  info.version = cstr(hdr + 48, 32);
  info.project = cstr(hdr + 80, 32);
  info.idf = cstr(hdr + 144, 32);

  // One pass over the image: SHA-256 + family fingerprint.
  int scores[kFamilyCount] = {0};
  int markers = 0;
  int bluetooth = 0, codes = 0;
  uint8_t code[2 * btaddr::PATTERN];  // the seam between two chunks, before lower-casing
  size_t codeKept = 0;
  const size_t CARRY = 32;
  size_t carry = 0;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  for (uint32_t done = 0; done < info.length;) {
    uint32_t n = min<uint32_t>(CHUNK, info.length - done);
    if (!src.read(info.offset + done, s_chunk + carry, n)) {
      mbedtls_sha256_free(&sha);
      info.error = "Could not read firmware file.";
      return false;
    }
    mbedtls_sha256_update(&sha, s_chunk + carry, n);
    size_t len = carry + n;
    // Where the Bluetooth address is set: across the seam, then in this chunk
    const size_t head = min<size_t>(n, btaddr::PATTERN - 1);
    memcpy(code + codeKept, s_chunk + carry, head);
    int at = btaddr::find(code, codeKept + head, 0);
    if (at >= 0) {
      codes++;
      info.bt = done - codeKept + at;
    }
    for (int from = 0; (at = btaddr::find(s_chunk + carry, n, from)) >= 0; from = at) {
      codes++;
      info.bt = done + at;
    }
    codeKept = min<size_t>(n, btaddr::PATTERN - 1);
    memcpy(code, s_chunk + len - codeKept, codeKept);
    // All matching is case-insensitive (the carried bytes are already lower).
    for (size_t i = carry; i < len; i++)
      if (s_chunk[i] >= 'A' && s_chunk[i] <= 'Z') s_chunk[i] += 32;
    markers += countToken(s_chunk, len, carry, LAUNCHER_MARKER);
    bluetooth += countToken(s_chunk, len, carry, "ble_init");  // ESP-IDF's controller driver
    for (int f = 0; f < kFamilyCount; f++)
      for (const Token& t : kFamilies[f].tokens)
        if (t.text) scores[f] += t.weight * countToken(s_chunk, len, carry, t.text);
    carry = min(CARRY, len);
    memmove(s_chunk, s_chunk + len - carry, carry);
    done += n;
    if (cb && (done % (64 * 1024) < CHUNK)) cb("Checking", done * 100 / info.length);
  }
  uint8_t digest[32];
  mbedtls_sha256_finish(&sha, digest);
  mbedtls_sha256_free(&sha);
  info.sha = hex(digest, 32);
  // The marker only exists in the launcher binary itself.
  info.isLauncher = markers > 0;
  // A repeater may contain that code too, but no Bluetooth to use it.
  if (!bluetooth)
    info.bt = btaddr::NO_BLUETOOTH;
  else if (codes != 1 || hdr[23] != 1)
    info.bt = btaddr::NOT_FOUND;
  if (info.bt > 0) {
    uint8_t b;
    if (!src.read(info.offset + info.bt, &b, 1)) {
      info.error = "Could not read firmware file.";
      return false;
    }
    if (b >> 4 != btaddr::STOCK)  // from a slot or a backup, with a number of its own
      info.sha = btaddr::stockSha(src, info.offset, info.length, info.bt);
  }

  int best = -1, bestScore = 0, second = 0;
  for (int f = 0; f < kFamilyCount; f++) {
    if (scores[f] > bestScore) {
      second = bestScore;
      bestScore = scores[f];
      best = f;
    } else if (scores[f] > second) {
      second = scores[f];
    }
  }
  if (best >= 0 && bestScore >= kMinScore && bestScore >= second * kMinRatio)
    info.family = kFamilies[best].id;

  info.ok = true;
  return true;
}

String shaOfPartition(const esp_partition_t* p, uint32_t length) {
  if (!p || length == 0 || length > p->size) return "";
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  for (uint32_t done = 0; done < length;) {
    uint32_t n = min<uint32_t>(CHUNK, length - done);
    if (esp_partition_read(p, done, s_chunk, n) != ESP_OK) {
      mbedtls_sha256_free(&sha);
      return "";
    }
    mbedtls_sha256_update(&sha, s_chunk, n);
    done += n;
    if (done % (256 * 1024) < CHUNK) vTaskDelay(1);
  }
  uint8_t d[32];
  mbedtls_sha256_finish(&sha, d);
  mbedtls_sha256_free(&sha);
  return hex(d, 32);
}

// ---------------------------------------------------------------------------

// Arduino-based firmware reports the ESP-IDF version in its app descriptor,
// which is useless to show. Prefer a version number from the file name
// ("firmware-heltec-v4-2.7.26.54e0d8d.bin" -> "2.7.26").
static String displayVersion(const String& fileName, const String& descVersion) {
  for (size_t i = 0; i < fileName.length(); i++) {
    if (!isdigit((unsigned char)fileName[i]) || (i > 0 && isdigit((unsigned char)fileName[i - 1])))
      continue;
    size_t j = i;
    int dots = 0;
    while (j < fileName.length()) {
      if (isdigit((unsigned char)fileName[j])) {
        j++;
      } else if (fileName[j] == '.' && dots < 2 && j + 1 < fileName.length() &&
                 isdigit((unsigned char)fileName[j + 1])) {
        dots++;
        j++;
      } else {
        break;
      }
    }
    if (dots >= 1) return fileName.substring(i, j);
  }
  if (descVersion.startsWith("esp-idf") || descVersion.length() > 20) return "";
  return descVersion;
}

static bool isGenericProject(const String& p) {
  return p.length() == 0 || p == "arduino-lib-builder" || p == "app-template";
}

// Decide whether `info` may replace the firmware of profile `p`.
static bool familyAllowed(const Profile& p, const ImageInfo& info, bool force, String& why) {
  const String& pf = p.family;
  const String& nf = info.family;
  if (pf != "unknown" && nf != "unknown") {
    if (pf == nf) return true;
    why = "This file is " + store::familyLabel(nf) + " firmware, but \"" + p.name + "\" is a " +
          store::familyLabel(pf) + " profile. Its saved data only works with " +
          store::familyLabel(pf) + ". Create a new profile for " + store::familyLabel(nf) +
          " instead.";
    return false;
  }
  if (force) return true;
  if (pf == "unknown" && nf == "unknown") {
    FwInfo* cur = store::slotInfo(p.slot);
    if (cur && !isGenericProject(info.project) && cur->project == info.project) return true;
  }
  why = "Could not confirm this is the same kind of firmware as \"" + p.name +
        "\". To install it anyway, put \"force\" in the file name (USB drive) or tick "
        "\"Install even if unrecognised\" (web page).";
  return false;
}

static bool writeImage(ImageSource& src, const ImageInfo& info, const esp_partition_t* part,
                       const Progress& cb, String& err) {
  esp_ota_handle_t h;
  launcher::mark("install: erase");
  if (cb) cb("Erasing", 0);
  // Sequential writes erase each sector just before it is written. Erasing a
  // whole 2.5 MB slot in one call blocks for many seconds with the flash
  // cache repeatedly off, which starved the USB task badly enough to trip the
  // watchdog when a firmware was installed from USB drive mode.
  esp_err_t e = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h);
  if (e != ESP_OK) {
    err = String("Could not prepare slot: ") + esp_err_to_name(e);
    return false;
  }
  for (uint32_t done = 0; done < info.length;) {
    uint32_t n = min<uint32_t>(CHUNK, info.length - done);
    if (!src.read(info.offset + done, s_chunk, n)) {
      esp_ota_abort(h);
      err = "Could not read firmware file.";
      return false;
    }
    e = esp_ota_write(h, s_chunk, n);
    if (e != ESP_OK) {
      esp_ota_abort(h);
      err = String("Flash write failed: ") + esp_err_to_name(e);
      return false;
    }
    done += n;
    vTaskDelay(1);  // flash work is long; let everything else run
    if (done % (256 * 1024) < CHUNK) log_w("install: %u KB of %u", (unsigned)(done / 1024),
                                           (unsigned)(info.length / 1024));
    if (cb && (done % (64 * 1024) < CHUNK)) cb("Writing", done * 100 / info.length);
  }
  launcher::mark("install: end");
  e = esp_ota_end(h);  // verifies the image
  if (e != ESP_OK) {
    err = String("Firmware failed verification: ") + esp_err_to_name(e);
    return false;
  }
  launcher::mark("install: verify");
  if (cb) cb("Verifying", 100);
  PartitionSource written(part);
  if ((info.bt > 0 ? btaddr::stockSha(written, 0, info.length, info.bt)
                   : shaOfPartition(part, info.length)) != info.sha) {
    err = "Firmware read back differently than written. Try again.";
    return false;
  }
  return true;
}

static uint32_t nextCreated() {
  uint32_t m = 0;
  for (auto& p : store::profiles()) m = max(m, p.created);
  return m + 1;
}

static void putSlotInfo(const FwInfo& fi) {
  auto& v = store::slots();
  for (auto& s : v)
    if (s.slot == fi.slot) {
      s = fi;
      return;
    }
  v.push_back(fi);
}

static void dropSlotInfo(const String& label) {
  auto& v = store::slots();
  for (size_t i = 0; i < v.size(); i++)
    if (v[i].slot == label) {
      v.erase(v.begin() + i);
      return;
    }
}

static String mb(uint32_t bytes) {
  char b[16];
  snprintf(b, sizeof(b), "%.2f MB", bytes / 1048576.0);
  return b;
}

InstallResult install(ImageSource& src, const InstallRequest& req, const Progress& cb) {
  InstallResult r;
  ImageInfo info;
  if (!inspect(src, info, cb)) {
    r.message = info.error;
    return r;
  }
  if (info.isLauncher) {
    r.message = "This is the MeshBoot launcher itself. Update it with: update.sh launcher";
    return r;
  }

  Profile* target = nullptr;
  if (!req.isNew) {
    target = store::findProfile(req.profile);
    if (!target) {
      r.message = "No profile called \"" + req.profile + "\".";
      return r;
    }
    String why;
    if (!familyAllowed(*target, info, req.force, why)) {
      r.message = why;
      return r;
    }
  }
  // The MeshBoot bootloader runs flash in DIO mode; a QIO app on it misreads
  // flash (the launcher itself did, in 0.9.0).
  if ((info.flashMode == 0 || info.flashMode == 1) && !req.force) {
    r.message = "This firmware is built for QIO flash mode, which doesn't work with the MeshBoot "
                "bootloader (DIO). Rebuild it with DIO flash mode, or install it anyway with "
                "\"force\" in the file name (USB drive) or the \"Install even if\" box (web).";
    return r;
  }
  if (req.isNew && store::profiles().size() >= MAX_PROFILES) {
    r.message = "Profile limit reached. Delete one first.";
    return r;
  }

  // 1. Identical image already installed? Share it.
  String chosen;
  bool needWrite = true;
  for (auto& s : store::slots()) {
    if (s.sha == info.sha && s.length == info.length && btaddr::stockSha(s) == info.sha) {
      chosen = s.slot;
      needWrite = false;
      break;
    }
  }

  // 2. Otherwise the smallest free slot that fits (keeps the old firmware
  //    until the new one is verified).
  if (needWrite) {
    uint32_t bestSize = UINT32_MAX;
    for (auto* p : store::allSlotPartitions()) {
      if (p->size < info.length || store::slotReferenced(p->label)) continue;
      if (p->size < bestSize) {
        bestSize = p->size;
        chosen = p->label;
      }
    }
  }

  // 3. Otherwise overwrite the target's own slot if nobody else uses it.
  bool inPlace = false;
  if (chosen.isEmpty() && target && !store::slotReferenced(target->slot, target->id)) {
    const esp_partition_t* p = store::slotPartition(target->slot);
    if (p && p->size >= info.length) {
      chosen = target->slot;
      inPlace = true;
    }
  }

  if (chosen.isEmpty()) {
    bool fitsAnywhere = false;
    for (auto* p : store::allSlotPartitions()) fitsAnywhere |= p->size >= info.length;
    r.message = fitsAnywhere
                    ? "No free firmware slot. Delete a profile that uses a different firmware "
                      "(its firmware is removed with it), then try again."
                    : "This firmware (" + mb(info.length) +
                          ") is larger than every slot. Use the 3-slot partition layout.";
    return r;
  }

  const esp_partition_t* part = store::slotPartition(chosen);
  if (needWrite) {
    dropSlotInfo(chosen);  // its old contents are about to be gone
    if (inPlace) {
      target->blocked = true;
      target->note = "Firmware update was interrupted. Upload the firmware again.";
      store::saveProfile(*target);
    }
    store::saveSlots();
    String err;
    if (!writeImage(src, info, part, cb, err)) {
      r.message = err;
      return r;
    }
  }

  FwInfo fi;
  fi.slot = chosen;
  fi.sha = info.sha;
  fi.length = info.length;
  fi.family = info.family;
  fi.version = displayVersion(req.sourceName, info.version);
  fi.project = info.project;
  fi.source = req.sourceName;
  fi.bt = info.bt;
  putSlotInfo(fi);

  Profile* p = target;
  Profile fresh;
  if (!p) {
    fresh.id = store::newId();
    String wanted = req.name.length() ? req.name : store::familyLabel(info.family);
    fresh.name = store::uniqueName(wanted);
    fresh.family = info.family;
    fresh.created = nextCreated();
    store::profiles().push_back(fresh);
    p = &store::profiles().back();
  } else if (p->family == "unknown" && info.family != "unknown") {
    p->family = info.family;
  }
  p->slot = chosen;
  p->blocked = false;
  p->note = "";
  btaddr::assign(*p);
  bool saved = store::saveProfile(*p) && store::saveSlots();
  store::gcSlots();
  if (!saved) {
    r.message = "The firmware was written, but the profile storage is full so it couldn't be "
                "recorded. Delete a profile to free space, then try again.";
    return r;
  }

  r.ok = true;
  r.profileId = p->id;
  String boardWarn = board::fileNameWarning(req.sourceName);
  r.message = (target ? "Updated \"" : "Created \"") + p->name + "\" with " +
              store::familyLabel(info.family) + (fi.version.length() ? " " + fi.version : "") +
              (needWrite ? "" : " (already installed, shared)") + ".";
  if (info.merged) r.message += " (App extracted from a full-flash image.)";
  if (info.bt == btaddr::NOT_FOUND)
    r.message += " MeshBoot can't give this firmware a Bluetooth address of its own, so the phone "
                 "has to forget the device when you switch to or from it.";
  else if (!target && info.bt > 0)
    r.message += " It has its own Bluetooth address: pair it with your phone as a new device.";
  if (info.family == "rnode")
    r.message += " Boot it, then run rnodeconf to set the firmware hash.";
  if (boardWarn.length()) r.message += " WARNING: " + boardWarn;
  return r;
}

InstallResult newProfileFromSlot(const String& slotLabel, const String& name) {
  InstallResult r;
  FwInfo* fi = store::slotInfo(slotLabel);
  if (!fi) {
    r.message = "That firmware is no longer installed.";
    return r;
  }
  if (store::profiles().size() >= MAX_PROFILES) {
    r.message = "Profile limit reached. Delete one first.";
    return r;
  }
  Profile p;
  p.id = store::newId();
  p.name = store::uniqueName(name.length() ? name : store::familyLabel(fi->family));
  p.family = fi->family;
  p.slot = slotLabel;
  p.created = nextCreated();
  btaddr::assign(p);
  store::profiles().push_back(p);
  store::saveProfile(p);
  r.ok = true;
  r.profileId = p.id;
  r.message = "Created \"" + p.name + "\" (new identity, shared firmware).";
  return r;
}

// ---------------------------------------------------------------------------

int adoptExisting() {
  if (!store::profiles().empty()) return 0;
  LauncherState& st = store::state();
  int made = 0;
  for (auto* part : store::allSlotPartitions()) {
    PartitionSource src(part);
    ImageInfo info;
    if (!inspect(src, info) || info.offset != 0 || info.isLauncher) continue;
    FwInfo fi;
    fi.slot = part->label;
    fi.sha = info.sha;
    fi.length = info.length;
    fi.family = info.family;
    fi.version = displayVersion("", info.version);
    fi.project = info.project;
    fi.source = "(imported)";
    fi.bt = info.bt;
    putSlotInfo(fi);

    Profile p;
    p.id = store::newId();
    p.name = store::uniqueName(store::familyLabel(info.family) + " (imported)");
    p.family = info.family;
    p.slot = part->label;
    p.created = nextCreated();
    if (info.bt > 0) {
      // Firmware that has run here before keeps the address it had, if it can
      uint8_t b = 0;
      src.read(info.bt, &b, 1);
      p.bt = b >> 4;
      for (auto& o : store::profiles())
        if (o.bt == p.bt) p.bt = 0;
      btaddr::assign(p);
    }
    store::profiles().push_back(p);
    store::saveProfile(p);
    if (made == 0) {
      // The workspace holds this firmware's data; the next check-in saves it.
      st.loaded = p.id;
      st.unsaved = {"*"};
      st.last = p.id;
    }
    made++;
  }
  if (made) {
    store::saveSlots();
    store::saveState();
  }
  return made;
}

// ---------------------------------------------------------------------------

static void blockUsers(const String& slot, const String& why) {
  for (auto& p : store::profiles()) {
    if (p.slot != slot || (p.blocked && p.note == why)) continue;
    p.blocked = true;
    p.note = why;
    store::saveProfile(p);
  }
}

static void unblockUsers(const String& slot, const String& note) {
  for (auto& p : store::profiles()) {
    if (p.slot != slot || (!p.blocked && note.isEmpty())) continue;
    p.blocked = false;
    p.note = note;
    store::saveProfile(p);
  }
}

void reconcileSlots(const Progress& cb) {
  auto& slots = store::slots();
  int i = 0;
  for (auto& s : slots) {
    if (cb) cb("Checking firmware", i++ * 100 / max<size_t>(1, slots.size()));
    const esp_partition_t* part = store::slotPartition(s.slot);
    if (!part) {
      blockUsers(s.slot, "Firmware slot no longer exists (partition layout changed).");
      continue;
    }
    if (btaddr::stockSha(s) == s.sha) {
      // Contents are as recorded: clear any block that reconcile itself set.
      for (auto& p : store::profiles()) {
        if (p.slot == s.slot && p.blocked && p.note.startsWith("Slot contents")) {
          p.blocked = false;
          p.note = "";
          store::saveProfile(p);
        }
      }
      continue;
    }
    PartitionSource src(part);
    ImageInfo info;
    if (inspect(src, info) && info.offset == 0 && info.family == s.family &&
        s.family != "unknown") {
      s.sha = info.sha;
      s.length = info.length;
      s.version = displayVersion("", info.version);
      s.project = info.project;
      s.source = "(flashed directly)";
      s.bt = info.bt;
      unblockUsers(s.slot, "Firmware was replaced outside the launcher.");
    } else {
      String what = info.ok ? store::familyLabel(info.family) + " firmware" : "an invalid image";
      blockUsers(s.slot, "Slot contents changed to " + what +
                             ". Upload the right firmware to this profile.");
    }
  }
  // Profiles pointing at a slot with no metadata at all.
  for (auto& p : store::profiles()) {
    if (!store::slotInfo(p.slot) && !p.blocked) {
      p.blocked = true;
      p.note = "No firmware installed. Upload firmware to this profile.";
      store::saveProfile(p);
    }
  }
  store::saveSlots();
}

}  // namespace installer
