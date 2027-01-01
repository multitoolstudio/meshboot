#include "launcher.h"

#include <LittleFS.h>
#include <esp_attr.h>
#include <esp_ota_ops.h>
#include <nvs_flash.h>

#include "btaddr.h"
#include "store.h"
#include "ui.h"
#include "workspace.h"

namespace launcher {

// Survives esp_restart() but not a power cycle.
static constexpr uint32_t RTC_MAGIC = 0x4D42534B;  // "MBSK"
RTC_NOINIT_ATTR static uint32_t s_rtcMagic;
RTC_NOINIT_ATTR static char s_rtcBoot[16];

bool takeSkipAutoboot() { return s_rtcMagic == RTC_MAGIC; }

String takeBootRequest() {
  String id;
  if (s_rtcMagic == RTC_MAGIC) {
    s_rtcBoot[sizeof(s_rtcBoot) - 1] = 0;
    id = s_rtcBoot;
  }
  s_rtcMagic = 0;
  s_rtcBoot[0] = 0;
  return id;
}

void restartToLauncher(const String& bootId) {
  s_rtcMagic = RTC_MAGIC;
  strlcpy(s_rtcBoot, bootId.c_str(), sizeof(s_rtcBoot));
  // Point the bootloader back at the factory (launcher) partition.
  const esp_partition_t* factory =
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  if (factory) esp_ota_set_boot_partition(factory);
  LittleFS.end();
  delay(100);
  esp_restart();
}

// Breadcrumbs: RTC memory survives a reset, and is only cleared by power loss.
RTC_NOINIT_ATTR static uint32_t s_markMagic;
RTC_NOINIT_ATTR static char s_markWhat[24];
static char s_markPrev[24];
static bool s_markRead = false;

void mark(const char* what) {
  s_markMagic = 0x4D42524B;  // "MBRK"
  strncpy(s_markWhat, what, sizeof(s_markWhat) - 1);
  s_markWhat[sizeof(s_markWhat) - 1] = 0;
}

const char* lastMark() {
  if (!s_markRead) {  // read once, before anything overwrites it
    s_markRead = true;
    if (s_markMagic == 0x4D42524B) {
      memcpy(s_markPrev, s_markWhat, sizeof(s_markPrev));
      s_markPrev[sizeof(s_markPrev) - 1] = 0;
    }
  }
  return s_markPrev;
}

static String s_checkInError;
String checkInError() { return s_checkInError; }

bool checkIn() {
  LauncherState& st = store::state();
  const bool session = st.session.length() > 0;
  String id = session ? st.session : (st.anyUnsaved() ? st.loaded : String(""));
  if (id.isEmpty()) return true;

  Profile* p = store::findProfile(id);
  if (!p) {  // deleted in the meantime
    st.session = "";
    st.unsaved.clear();
    store::saveState();
    return true;
  }

  // After a firmware session every partition may have changed. Otherwise
  // this is a retry: only the partitions that failed last time are saved,
  // because the others' snapshots are good and the launcher itself may have
  // touched the workspace since (Wi-Fi calibration data in NVS).
  std::vector<String> failed, done;
  for (auto* part : ws::partitions()) {
    if (!session && !st.isUnsaved(part->label)) continue;
    String label = String("Saving ") + part->label;
    if (ws::save(part, store::profileDir(p->id) + "/" + ws::snapshotName(part),
                 [&](int pct) { ui::progress(p->name, label, pct); })) {
      done.push_back(part->label);
    } else {
      failed.push_back(part->label);
      s_checkInError = ws::lastError();
    }
  }
  for (auto& l : done)
    if (!p->hasSaved(l)) p->saved.push_back(l);
  if (!store::saveProfile(*p)) {
    failed.insert(failed.end(), done.begin(), done.end());
    s_checkInError = "storage full";
  }

  st.loaded = p->id;
  st.session = "";
  st.unsaved = failed;
  store::saveState();
  return failed.empty();
}

String cantStart(const Profile& p) {
  if (p.blocked) return p.note.length() ? p.note : "This profile can't start right now.";
  if (!store::slotPartition(p.slot) || !store::slotInfo(p.slot))
    return "This profile has no firmware installed.";
  const LauncherState& st = store::state();
  if (st.anyUnsaved() && st.loaded != p.id) {
    Profile* other = store::findProfile(st.loaded);
    return "Data from \"" + (other ? other->name : String("another profile")) +
           "\" could not be saved (storage full). Start that profile, or free space by "
           "deleting a profile, before switching.";
  }
  return "";
}

String bootProfile(const String& key) {
  mark("boot: prepare");
  Profile* p = store::findProfile(key);
  if (!p) return "That profile no longer exists.";
  String why = cantStart(*p);
  if (why.length()) return why;
  const esp_partition_t* app = store::slotPartition(p->slot);
  LauncherState& st = store::state();

  // Profiles that share a slot take turns with its Bluetooth address. If that
  // can't be changed the profile still starts, and only the pairing suffers.
  FwInfo* fw = store::slotInfo(p->slot);
  if (fw && fw->bt > 0) {
    ui::progress(p->name, "Bluetooth address", 0);
    String err;
    if (!btaddr::apply(*fw, btaddr::numberOf(*p), err)) log_e("Bluetooth address: %s", err.c_str());
  }
  mark("boot: prepare");

  // The launcher itself never uses NVS after this point; release it so the
  // raw restore below can't be undone by a cached write.
  nvs_flash_deinit();

  // If this profile's data is already in the workspace, only NVS needs
  // refreshing (the Arduino core may have touched it while the menu ran).
  // A partition whose last save failed is left exactly as it is: the
  // workspace is the only up-to-date copy of it.
  bool full = st.loaded != p->id;
  if (full) {
    st.loaded = "";  // workspace is in flux until the restore finishes
    store::saveState();
  }
  for (auto* part : ws::partitions()) {
    if (!full && (part->subtype != ESP_PARTITION_SUBTYPE_DATA_NVS || st.isUnsaved(part->label)))
      continue;
    String label = String("Loading ") + part->label;
    bool ok = ws::restore(part, store::profileDir(p->id) + "/" + ws::snapshotName(part),
                          p->hasSaved(part->label),
                          [&](int pct) { ui::progress(p->name, label, pct); });
    if (!ok) {
      if (full) {
        st.loaded = "";
        store::saveState();
      }
      nvs_flash_init();
      return String("Could not load ") + part->label + " for \"" + p->name + "\": " +
             ws::lastError() + ". Its saved data is untouched.";
    }
  }

  st.loaded = p->id;
  st.session = p->id;
  st.last = p->id;
  st.bootCounter++;
  p->lastUsed = st.bootCounter;
  store::saveProfile(*p);
  store::saveState();

  esp_err_t e = esp_ota_set_boot_partition(app);  // also verifies the image
  if (e != ESP_OK) {
    st.session = "";
    store::saveState();
    p->blocked = true;
    p->note = String("Firmware failed verification (") + esp_err_to_name(e) +
              "). Upload it again.";
    store::saveProfile(*p);
    nvs_flash_init();
    return p->note;
  }

  ui::message("Starting", p->name, "", "Press RST to return", "to MeshBoot");
  LittleFS.end();
  delay(400);
  s_rtcMagic = 0;
  esp_restart();
  return "";  // unreachable
}

}  // namespace launcher
