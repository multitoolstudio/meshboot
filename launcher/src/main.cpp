// MeshBoot launcher for the LilyGO T-Beam 1W and Heltec WiFi LoRa 32 V4.
//
// Power-on (or RST) always lands here thanks to the MeshBoot bootloader. The
// launcher then:
//   1. saves the data of the profile that ran last ("check-in"),
//   2. checks every firmware slot still holds what it should,
//   3. shows the menu with a countdown to the default profile,
//   4. loads the chosen profile's data and reboots into its firmware.

#include <Arduino.h>
#include <USB.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>

#include "board.h"
#include "btaddr.h"
#include "config.h"
#include "drive.h"
#include "installer.h"
#include "launcher.h"
#include "store.h"
#include "ui.h"
#include "usbmode.h"
#include "webmode.h"
#include "workspace.h"



// FatFs, the web server and the installer nest fairly deep; give the main
// task room to spare.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

// Lets update.sh say which version it is about to flash.
__attribute__((used)) static const char kVersionTag[] = "MeshBoot-version=" MESHBOOT_VERSION;

// While the launcher runs, the boot target must be the launcher itself: if it
// ever crashes or resets, the chip should come back here, not into whichever
// firmware ran last (possibly with another profile's data half-loaded).
// bootProfile() points it at the chosen firmware just before restarting.
static void pinBootToLauncher() {
  const esp_partition_t* factory =
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  const esp_partition_t* next = esp_ota_get_boot_partition();
  if (factory && next != factory) esp_ota_set_boot_partition(factory);
}

static const char* crashReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_PANIC: return "a crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "a watchdog timeout";
    case ESP_RST_BROWNOUT: return "low power (brownout)";
    default: return nullptr;
  }
}

static bool partitionBlank(const char* label) {
  const esp_partition_t* p =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
  if (!p) return false;
  uint32_t buf[256];
  for (uint32_t off = 0; off < 8192; off += sizeof(buf)) {
    if (esp_partition_read(p, off, buf, sizeof(buf)) != ESP_OK) return false;
    for (uint32_t w : buf)
      if (w != 0xFFFFFFFF) return false;
  }
  return true;
}

// Returns true if the store was just created (first start after bootstrap or
// after update.sh reset-store). A store that exists but can't be mounted is
// never formatted here: a misread (as in 0.9.0) looks exactly like damage.
static bool mountStoreOrDie() {
  if (store::mount(false)) return false;
  if (partitionBlank(STORE_LABEL)) {
    ui::message("MeshBoot", "First start:", "preparing storage...");
    if (store::mount(true)) return true;
  }
  // Stay here; there is nothing safe to do without the store.
  ui::message("Can't read profiles", "Nothing was changed.", "On a computer run", "update.sh backup, then",
              "update.sh reset-store");
  for (;;) delay(1000);
}

static void fail(const String& title, const String& msg, uint32_t timeoutMs = 0) {
  ui::longText(title, msg, timeoutMs);
}

// What the countdown starts: the default profile, unless another one's data
// couldn't be saved. Then only that one can start, and it should, or a node
// nobody is looking at would stay in the menu.
static Profile* countdownProfile() {
  const LauncherState& st = store::state();
  return store::findProfile(st.anyUnsaved() ? st.loaded : st.last);
}

// --- menu -----------------------------------------------------------------------

enum : int { ITEM_USB = -1, ITEM_WIFI = -2, ITEM_NONE = -100 };

static void runMenu(bool autoboot) {
  for (;;) {
    auto& profiles = store::profiles();
    const LauncherState& st = store::state();
    Profile* def = countdownProfile();

    std::vector<ui::MenuItem> items;
    std::vector<int> map;  // item index -> profile index or ITEM_*
    int sel = 0;
    for (size_t i = 0; i < profiles.size(); i++) {
      const Profile& p = profiles[i];
      FwInfo* fi = store::slotInfo(p.slot);
      ui::MenuItem it;
      it.label = p.name;
      it.detail = p.blocked ? "Can't start: see Wi-Fi"
                            : store::familyLabel(p.family) + (fi ? " " + fi->version : String(""));
      it.badge = p.blocked ? '!' : (p.id == st.last ? '*' : 0);
      if (def && p.id == def->id) sel = items.size();
      items.push_back(it);
      map.push_back(i);
    }
    items.push_back({"USB drive mode", "Add/update via USB", 0});
    map.push_back(ITEM_USB);
    items.push_back({"Wi-Fi mode", "Manage in a browser", 0});
    map.push_back(ITEM_WIFI);

    bool counting = autoboot && def && !def->blocked;
    uint32_t start = millis();
    int chosen = ITEM_NONE;

    ui::waitRelease();
    while (chosen == ITEM_NONE) {
      String corner;
      if (counting) {
        uint32_t elapsed = min<uint32_t>(AUTOBOOT_MS, millis() - start);
        corner = String((AUTOBOOT_MS - elapsed + 999) / 1000) + "s";
      }
      ui::menu("MeshBoot", corner, items, sel);
      ui::Btn b = ui::poll();
      if (b == ui::Btn::Short) {
        counting = false;
        sel = (sel + 1) % items.size();
      } else if (b == ui::Btn::Long) {
        counting = false;
        chosen = map[sel];
      } else if (counting && millis() - start >= AUTOBOOT_MS) {
        for (size_t i = 0; i < profiles.size(); i++)
          if (profiles[i].id == def->id) chosen = i;
        counting = false;
      }
      delay(15);
    }
    autoboot = false;

    if (chosen == ITEM_USB) usbmode::run();
    if (chosen == ITEM_WIFI) webmode::run();
    fail("Can't start", launcher::bootProfile(profiles[chosen].id));  // returns only on failure
  }
}

// Without a display: count down to the default profile; a short press opens
// USB drive mode, a hold opens Wi-Fi mode. With nothing to start, or after a
// start failed, Wi-Fi mode (the page shows why a profile can't start).
static void runHeadless() {
  Profile* def = countdownProfile();
  if (!def || launcher::cantStart(*def).length()) webmode::run();
  ui::waitRelease();
  for (uint32_t start = millis(); millis() - start < AUTOBOOT_MS; delay(15)) {
    ui::Btn b = ui::poll();
    if (b == ui::Btn::Short) usbmode::run();
    if (b == ui::Btn::Long) webmode::run();
  }
  log_w("Can't start: %s", launcher::bootProfile(def->id).c_str());
  webmode::run();
}

// --- setup ---------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  USB.begin();
  pinBootToLauncher();
  board::begin();
  ui::begin();
  ui::message("MeshBoot", "v" MESHBOOT_VERSION);
  const char* where = launcher::lastMark();
  if (const char* why = crashReason()) {
    // Only the launcher can be running here (see pinBootToLauncher), so this
    // was the launcher failing. Say so instead of silently carrying on.
    ui::longText("MeshBoot", String("The launcher restarted after ") + why +
                                 (*where ? String(", while: ") + where : String("")) +
                                 ". Nothing was lost. If this keeps happening, note what you "
                                 "were doing and report it, including the \"while\" part.",
                 NOTICE_MS);
  }
  asm volatile("" ::"r"(kVersionTag));  // keep the tag in the binary
  log_w("MeshBoot %s on %s%s", MESHBOOT_VERSION, board::name(), ui::headless() ? " (headless)" : "");

  bool firstStart = mountStoreOrDie();
  store::load();
  btaddr::recover();
  drive::begin();
  if (firstStart && installer::adoptExisting() > 0)
    ui::message("MeshBoot", "Importing existing", "firmware and data...");

  // Set when the launcher restarted itself (after USB/Wi-Fi mode).
  bool skipAutoboot = launcher::takeSkipAutoboot();
  String bootRequest = launcher::takeBootRequest();

  if (!launcher::checkIn()) {
    Profile* p = store::findProfile(store::state().loaded);
    fail("Not saved",
         "Couldn't save data for \"" + (p ? p->name : String("?")) + "\" (" +
             launcher::checkInError() +
             "). Nothing is lost: it stays on the device, but only that profile can start "
             "until this is fixed. Free space by deleting a profile in Wi-Fi or USB mode.",
         NOTICE_MS);
  }
  ws::releasePristine();

  // Slots only change behind the launcher's back while a firmware runs or
  // over USB (esptool), both of which end in a reset the launcher didn't do.
  if (!skipAutoboot || firstStart)
    installer::reconcileSlots(
        [](const char* stage, int pct) { ui::progress("MeshBoot", stage, pct); });

  btaddr::migrate();

#ifdef MESHBOOT_SELFTEST
  usbmode::selfTest("slot2");
  for (auto& p : store::profiles()) log_e("SELFTEST profile %s: %s (%s)", p.id.c_str(), p.name.c_str(), p.slot.c_str());
  for (;;) delay(1000);
#endif
  if (bootRequest.length()) fail("Can't start", launcher::bootProfile(bootRequest));
  if (ui::headless()) runHeadless();
  runMenu(!skipAutoboot);
}

void loop() { delay(1000); }
