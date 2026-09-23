// USB drive mode.
//
// The drive shows one folder per profile. Folders are matched to profiles by
// the PROFILE.ID file inside them, not by name, so renaming a folder renames
// the profile. What the user can do:
//
//   copy x.bin into NEW\ (or the drive root)  -> new profile named "x"
//   make a folder "Name", copy a .bin into it -> new profile named "Name"
//   copy a .bin into an existing profile      -> update that profile's firmware
//   rename a profile folder                   -> rename the profile
//   delete a profile folder                   -> delete profile + data (confirmed on device)
//
// A .bin of the wrong firmware family dropped into a profile folder is refused
// and explained in RESULTS.TXT; the profile keeps its old firmware and data.

#include "usbmode.h"

#include <USB.h>
#include <USBMSC.h>

#include "board.h"
#include "config.h"
#include "drive.h"
#include "installer.h"
#include "launcher.h"
#include "store.h"
#include "ui.h"

namespace usbmode {

static USBMSC s_msc;
static volatile bool s_ejected = false;

static const char* kCRLF = "\r\n";

// Names starting with "." are hidden files, e.g. the "._x.bin" metadata
// files macOS writes next to every file copied onto a FAT drive.
static bool isBin(const String& n) {
  if (n.startsWith(".")) return false;
  String l = n;
  l.toLowerCase();
  return l.endsWith(".bin");
}

static bool isSystemDir(const String& n) {
  return n.equalsIgnoreCase("NEW") || n.equalsIgnoreCase("System Volume Information") ||
         n.startsWith(".") || n.startsWith("$");
}

static bool hasForce(const String& n) {
  String l = n;
  l.toLowerCase();
  return l.indexOf("force") >= 0;
}

static String stem(const String& n) {
  int dot = n.lastIndexOf('.');
  return dot > 0 ? n.substring(0, dot) : n;
}

struct Entry {
  String name;
  bool dir;
};

static std::vector<Entry> listDir(const String& p) {
  std::vector<Entry> out;
  FF_DIR d;
  if (f_opendir(&d, drive::path(p).c_str()) != FR_OK) return out;
  FILINFO fi;
  while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    if (fi.fattrib & (AM_HID | AM_SYS)) continue;
    out.push_back({String(fi.fname), (fi.fattrib & AM_DIR) != 0});
  }
  f_closedir(&d);
  return out;
}

static String joinPath(const String& dir, const String& name) {
  return dir == "/" ? "/" + name : dir + "/" + name;
}

// ---------------------------------------------------------------------------
// device -> drive

static String readme() {
  String s;
  s += "MeshBoot USB drive\r\n==================\r\n\r\n";
  s += "Each folder is a profile: one identity (keys, contacts, channels,\r\n";
  s += "settings) running one firmware. Profiles can share a firmware file.\r\n\r\n";
  s += "New profile\r\n";
  s += "  Copy a firmware .bin into NEW. The profile is named after the file.\r\n";
  s += "  Or create a folder with the name you want and copy the .bin into it.\r\n\r\n";
  s += "Update a profile's firmware\r\n";
  s += "  Copy the new .bin into that profile's folder. It must be the same kind\r\n";
  s += "  of firmware (Meshtastic, MeshCore, RNode). Contacts, keys and settings\r\n";
  s += "  are kept.\r\n\r\n";
  s += "Rename: rename the folder.\r\n";
  s += "Delete: delete the folder. You will be asked to confirm on the device.\r\n\r\n";
  s += "When you're done, eject the drive.\r\n";
  s += "RESULTS.TXT shows what happened last time.\r\n\r\n";
  s += String("Use the ESP32-S3 ") + board::name() + " .bin. Merged \"factory\" images are fine.\r\n";
  s += "Put \"force\" in a file name to install firmware MeshBoot can't identify.\r\n";
  return s;
}

static String infoText(const Profile& p) {
  FwInfo* fi = store::slotInfo(p.slot);
  String s = "Profile:  " + p.name + kCRLF;
  s += "Firmware: " + store::familyLabel(p.family);
  if (fi && fi->version.length()) s += " " + fi->version;
  s += kCRLF;
  if (fi && fi->source.length()) s += "From:     " + fi->source + kCRLF;
  s += "Status:   " + String(p.blocked ? "BLOCKED - " + p.note : "Ready") + kCRLF;
  if (p.id == store::state().last) s += "Starts by default at power-on." + String(kCRLF);
  s += kCRLF;
  s += "Update: copy a new " + store::familyLabel(p.family) + " .bin into this folder." + kCRLF;
  s += "Rename: rename this folder.  Delete: delete this folder." + String(kCRLF);
  s += kCRLF + String("Do not edit or delete PROFILE.ID.") + kCRLF;
  return s;
}

static void syncToDrive() {
  drive::writeText("/README.TXT", readme());
  if (!drive::exists("/NEW")) f_mkdir(drive::path("/NEW").c_str());

  // Which folder belongs to which profile?
  std::vector<std::pair<String, String>> owned;  // id -> folder
  for (auto& e : listDir("/")) {
    if (!e.dir || isSystemDir(e.name)) continue;
    String id = drive::readText("/" + e.name + "/PROFILE.ID", 16);
    id.trim();
    if (id.isEmpty()) continue;
    bool dup = false;
    for (auto& o : owned) dup |= o.first == id;
    if (store::findProfile(id) && store::findProfile(id)->id == id && !dup) {
      owned.push_back({id, e.name});
    } else {
      drive::removeTree("/" + e.name);  // profile deleted elsewhere, or a stray copy
    }
  }

  for (auto& p : store::profiles()) {
    String want = store::sanitizeName(p.name);
    String have;
    for (auto& o : owned)
      if (o.first == p.id) have = o.second;
    if (have.length() && have != want) {
      if (!drive::exists("/" + want) &&
          f_rename(drive::path("/" + have).c_str(), drive::path("/" + want).c_str()) == FR_OK)
        have = want;
    }
    if (have.isEmpty()) {
      have = drive::exists("/" + want) ? want + " (" + p.id + ")" : want;
      f_mkdir(drive::path("/" + have).c_str());
      drive::writeText("/" + have + "/PROFILE.ID", p.id);
    }
    drive::writeText("/" + have + "/INFO.TXT", infoText(p));
  }
}

// ---------------------------------------------------------------------------
// drive -> device

struct Action {
  enum Kind { New, Update, Rename, Delete } kind;
  String profileId;
  String file;     // drive path of the .bin
  String name;
  String folder;   // folder that should own the new profile
  bool force = false;
};

static void progressUi(const char* stage, int pct) { ui::progress("Installing", stage, pct); }

static String processDrive() {
  std::vector<Action> acts;
  std::vector<String> seen;
  String log;

  for (auto& e : listDir("/")) {
    if (!e.dir) {
      if (isBin(e.name)) acts.push_back({Action::New, "", "/" + e.name, stem(e.name), "", hasForce(e.name)});
      continue;
    }
    if (e.name.equalsIgnoreCase("NEW")) {
      for (auto& f : listDir("/" + e.name))
        if (!f.dir && isBin(f.name))
          acts.push_back({Action::New, "", "/" + e.name + "/" + f.name, stem(f.name), "", hasForce(f.name)});
      continue;
    }
    if (isSystemDir(e.name)) continue;

    String dir = "/" + e.name;
    String id = drive::readText(dir + "/PROFILE.ID", 16);
    id.trim();
    Profile* p = store::findProfile(id);
    if (p && p->id != id) p = nullptr;  // must match the id exactly
    bool dup = false;
    for (auto& s : seen) dup |= s == id;
    if (p && dup) {  // user copied a profile folder
      f_unlink(drive::path(dir + "/PROFILE.ID").c_str());
      log += "NOTE: \"" + e.name +
             "\" is a copy of another profile's folder. Copying a folder does not copy an "
             "identity; it will be treated as a new profile if it contains a .bin.\r\n";
      p = nullptr;
    }

    std::vector<String> bins;
    for (auto& f : listDir(dir))
      if (!f.dir && isBin(f.name)) bins.push_back(f.name);

    if (p) {
      seen.push_back(id);
      if (e.name != store::sanitizeName(p->name))
        acts.push_back({Action::Rename, p->id, "", e.name, ""});
      for (size_t i = 0; i < bins.size(); i++) {
        if (i > 0) {
          log += "SKIPPED: " + bins[i] + " in \"" + e.name +
                 "\" - only one firmware file per folder at a time.\r\n";
          f_unlink(drive::path(dir + "/" + bins[i]).c_str());
          continue;
        }
        acts.push_back({Action::Update, p->id, dir + "/" + bins[i], "", "", hasForce(bins[i])});
      }
    } else if (!bins.empty()) {
      acts.push_back({Action::New, "", dir + "/" + bins[0], e.name, e.name, hasForce(bins[0])});
      for (size_t i = 1; i < bins.size(); i++) f_unlink(drive::path(dir + "/" + bins[i]).c_str());
    }
  }

  // Profiles whose folder is gone. More than one at once looks like a
  // reformatted or unreadable drive rather than a decision, so nothing is
  // deleted then.
  std::vector<Action> dels;
  for (auto& p : store::profiles()) {
    bool found = false;
    for (auto& s : seen) found |= s == p.id;
    if (!found) dels.push_back({Action::Delete, p.id, "", p.name, ""});
  }
  if (dels.size() == 1)
    acts.push_back(dels[0]);
  else if (dels.size() > 1)
    log += "NOTE: " + String(dels.size()) +
           " profile folders are missing, so nothing was deleted (the drive may have been "
           "reformatted). Delete one profile folder per session, or use Wi-Fi mode.\r\n";

  // Renames first, then installs, then deletions (which need confirmation).
  for (auto kind : {Action::Rename, Action::Update, Action::New, Action::Delete}) {
    for (auto& a : acts) {
      if (a.kind != kind) continue;
      if (kind == Action::Rename) {
        Profile* p = store::findProfile(a.profileId);
        if (!p) continue;
        String old = p->name;
        p->name = store::uniqueName(a.name, p->id);
        store::saveProfile(*p);
        log += "RENAMED: \"" + old + "\" to \"" + p->name + "\"\r\n";
      } else if (kind == Action::Update || kind == Action::New) {
        InstallRequest req;
        req.isNew = kind == Action::New;
        req.profile = a.profileId;
        req.name = a.name;
        req.force = a.force;
        req.sourceName = a.file.substring(a.file.lastIndexOf('/') + 1);
        InstallResult r;
        {
          drive::FileSource src(a.file);  // closed at end of scope, before unlink
          if (!src.ok())
            r.message = "Could not open " + a.file;
          else
            r = installer::install(src, req, progressUi);
        }
        log += String(r.ok ? "OK: " : "FAILED: ") + req.sourceName + " - " + r.message + "\r\n";
        f_unlink(drive::path(a.file).c_str());
        if (r.ok && a.folder.length())
          drive::writeText("/" + a.folder + "/PROFILE.ID", r.profileId);
      } else if (kind == Action::Delete) {
        Profile* p = store::findProfile(a.profileId);
        if (!p) continue;
        if (ui::confirm("Folder was deleted", "Delete " + p->name + "?", "Data can't be undone")) {
          String n = p->name;
          store::deleteProfile(a.profileId);
          log += "DELETED: \"" + n + "\" and its saved data.\r\n";
        } else {
          log += "KEPT: \"" + p->name + "\" (its folder will come back).\r\n";
        }
      }
    }
  }

  if (log.isEmpty()) log = "No changes.\r\n";
  launcher::mark("usb: results file");
  drive::writeText("/RESULTS.TXT", "Last USB session\r\n\r\n" + log);
  return log;
}

// ---------------------------------------------------------------------------

static int32_t onRead(uint32_t lba, uint32_t offset, void* buf, uint32_t size) {
  return drive::readBytes(lba * 512 + offset, static_cast<uint8_t*>(buf), size) ? size : -1;
}
// Runs in TinyUSB's "usbd" task, which has the highest priority in the
// system. Hosts often send a whole file at once (Linux does it on unmount),
// so without a pause the flash work here can starve the idle task long
// enough to trip the task watchdog. Give the rest of the system a tick at
// least every 20 ms of work.
static int32_t onWrite(uint32_t lba, uint32_t offset, uint8_t* buf, uint32_t size) {
  static uint32_t lastYield = 0;
  bool ok = drive::writeBytes(lba * 512 + offset, buf, size);
  if (millis() - lastYield >= 20) {
    vTaskDelay(1);
    lastYield = millis();
  }
  return ok ? size : -1;
}
static bool onStartStop(uint8_t, bool start, bool loadEject) {
  if (loadEject && !start) s_ejected = true;
  return true;
}

#ifdef MESHBOOT_SELFTEST
// Emulator test: exercise the same code paths as a USB session without USB.
// Copies the image in `srcSlot` into NEW\ on the drive, then applies the drive.
static volatile bool s_stormDone = false;
static void usbStorm(void*) {
  static uint8_t blk[4096];
  for (uint32_t i = 0; i < sizeof(blk); i++) blk[i] = i * 7;
  // 1.25 MB of sequential writes, the way Linux flushes a copied file.
  for (uint32_t lba = 2048; lba < 2048 + 2560; lba += 8) onWrite(lba, 0, blk, sizeof(blk));
  s_stormDone = true;
  vTaskDelete(nullptr);
}

void selfTest(const char* srcSlot) {
  log_e("SELFTEST usb write storm start");
  // Pinned to core 0, whose idle task the watchdog checks: the worst case.
  xTaskCreatePinnedToCore(usbStorm, "usbd-sim", 4096, nullptr, configMAX_PRIORITIES - 1, nullptr, 0);
  while (!s_stormDone) delay(50);
  drive::flush();
  log_e("SELFTEST usb write storm survived");
  log_e("SELFTEST freshDrive=%d", freshDrive());
  syncToDrive();
  log_e("SELFTEST sync done, free=%u", (unsigned)drive::freeBytes());
  const esp_partition_t* src = store::slotPartition(srcSlot);
  PartitionSource ps(src);
  ImageInfo info;
  installer::inspect(ps, info);
  FIL* f = static_cast<FIL*>(calloc(1, sizeof(FIL)));
  f_open(f, drive::path("/NEW/MeshCore.bin").c_str(), FA_CREATE_ALWAYS | FA_WRITE);
  static uint8_t buf[4096];
  for (uint32_t off = 0; off < info.length; off += sizeof(buf)) {
    uint32_t n = min<uint32_t>(sizeof(buf), info.length - off);
    ps.read(off, buf, n);
    UINT w;
    f_write(f, buf, n, &w);
  }
  f_close(f);
  free(f);
  log_e("SELFTEST copied %u bytes to NEW/MeshCore.bin", (unsigned)info.length);
  // Erase the slot the file came from, so the installer has to write and
  // verify the whole image instead of noticing it is already installed.
  esp_partition_erase_range(src, 0, src->size);
  String log = processDrive();
  log_e("SELFTEST results: %s", log.c_str());
  syncToDrive();
  drive::unmount();
  log_e("SELFTEST done");
}
#endif

// The drive only ever holds files in transit, so each session starts from a
// freshly formatted volume: nothing left behind by an earlier failed session
// (a half-written file table, a stale upload) can get in the way. Only the
// previous session's RESULTS.TXT is carried over.
bool freshDrive() {
  String results;
  if (drive::mount()) {
    results = drive::readText("/RESULTS.TXT", 8192);
    launcher::mark("usb: unmount");
    drive::unmount();
  }
  if (!drive::format() || !drive::mount()) return false;
  if (results.length()) drive::writeText("/RESULTS.TXT", results);
  return true;
}

void run() {
  ui::message("USB drive", "Preparing...");
  if (!freshDrive()) {
    ui::longText("USB drive", "The drive partition is missing. Re-run update.sh bootstrap.");
    launcher::restartToLauncher();
  }
  syncToDrive();
  drive::unmount();

  s_ejected = false;
  s_msc.vendorID("MeshBoot");
  s_msc.productID("Profiles");
  s_msc.productRevision("1.0");
  s_msc.onRead(onRead);
  s_msc.onWrite(onWrite);
  s_msc.onStartStop(onStartStop);
  s_msc.isWritable(true);
  s_msc.mediaPresent(true);
  s_msc.begin(drive::sectorCount(), 512);
  USB.begin();

  ui::message("USB drive mode", "Copy/rename/delete", "on your computer,", "then eject the drive.",
              String("(or hold ") + board::buttonName() + ")");
  ui::waitRelease();
  for (;;) {
    drive::flushIfIdle(400);
    if (s_ejected) break;
    if (ui::poll() == ui::Btn::Long) break;
    delay(5);
  }
  s_msc.mediaPresent(false);
  delay(300);
  s_msc.end();  // no USB callbacks while the flash is busy installing
  drive::flush();

  launcher::mark("usb: apply");
  ui::message("USB drive", "Applying changes...");
  String log;
  if (drive::mount()) {
    log = processDrive();
    launcher::mark("usb: sync drive");
    syncToDrive();  // folders now reflect the result
    drive::unmount();
  } else {
    log = "The drive could not be read, so nothing was changed. It has been reset.";
  }
  ui::longText("Results", log);
  launcher::restartToLauncher();
}

}  // namespace usbmode
