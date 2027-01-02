// Wi-Fi mode: the device becomes a hotspot and serves a management page at
// http://192.168.4.1. update.sh talks to the same JSON API with curl.
//
//   GET  /api/state
//   POST /api/upload?mode=new&name=...            (multipart, field "file")
//   POST /api/upload?mode=update&profile=...&force=0|1
//   POST /api/create?slot=...&name=...            new identity, existing firmware
//   POST /api/rename?profile=...&name=...
//   POST /api/default?profile=...
//   POST /api/bluetooth?profile=...&own=0|1       own or stock Bluetooth address
//   POST /api/delete?profile=...
//   POST /api/boot?profile=...
//   POST /api/exit
//
// "profile" accepts a profile id or its name (case-insensitive).
//
// Every POST must carry the header "X-MeshBoot: 1". Browsers can't add a
// custom header to a cross-site request without the server's consent, so a
// web page open on another tab can't drive the API. The hotspot password is
// new for every session and only shown on the device's screen.

#include "webmode.h"

#include <ArduinoJson.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_random.h>

#include "board.h"
#include "btaddr.h"
#include "config.h"
#include "drive.h"
#include "installer.h"
#include "launcher.h"
#include "store.h"
#include "ui.h"
#include "usbmode.h"
#include "web_page.h"

namespace webmode {

static WebServer s_server(80);
static const char* kUploadTmp = "/UPLOAD.TMP";
static FIL s_upFile;  // static, never on the stack (it holds a 4 KB buffer)
static bool s_upOpen = false;
static bool s_upFailed = false;
static String s_upName;
static String s_bootRequest;
static bool s_exit = false;
static String s_ssid;
static String s_pass;

static void sendJson(JsonDocument& d, int code = 200) {
  String out;
  serializeJson(d, out);
  s_server.send(code, "application/json", out);
}

static void reply(bool ok, const String& msg, const String& id = "") {
  JsonDocument d;
  d["ok"] = ok;
  d["message"] = msg;
  if (id.length()) d["profileId"] = id;
  sendJson(d, 200);
}

static void idleScreen(const String& extra = "") {
  ui::message("Wi-Fi mode", "WiFi: " + s_ssid, "Pass: " + s_pass, "http://192.168.4.1",
              extra.length() ? extra : String("Hold ") + board::buttonName() + " to exit");
}

// --- handlers -----------------------------------------------------------------

static void handleState() {
  JsonDocument d;
  d["version"] = MESHBOOT_VERSION;
  d["board"] = board::name();
  if (board::problem().length()) d["boardProblem"] = board::problem();
  d["unsaved"] = store::state().anyUnsaved();
  JsonArray profiles = d["profiles"].to<JsonArray>();
  for (auto& p : store::profiles()) {
    JsonObject o = profiles.add<JsonObject>();
    o["id"] = p.id;
    o["name"] = p.name;
    o["family"] = p.family;
    o["familyLabel"] = store::familyLabel(p.family);
    o["slot"] = p.slot;
    o["blocked"] = p.blocked;
    o["note"] = p.note;
    o["isDefault"] = p.id == store::state().last;
    o["isLoaded"] = p.id == store::state().loaded;
    FwInfo* fw = store::slotInfo(p.slot);
    o["bluetooth"] = !fw || fw->bt == btaddr::NO_BLUETOOTH ? "none"
                     : fw->bt < 0                          ? "fixed"
                     : btaddr::numberOf(p) != btaddr::STOCK ? "own"
                                                           : "stock";
    o["dataBytes"] = store::profileBytes(p.id);
  }
  JsonArray fw = d["firmware"].to<JsonArray>();
  for (auto& s : store::slots()) {
    JsonObject o = fw.add<JsonObject>();
    o["slot"] = s.slot;
    o["family"] = s.family;
    o["familyLabel"] = store::familyLabel(s.family);
    o["version"] = s.version;
    o["source"] = s.source;
    o["length"] = s.length;
    JsonArray users = o["users"].to<JsonArray>();
    for (auto& p : store::profiles())
      if (p.slot == s.slot) users.add(p.name);
  }
  JsonArray slots = d["slots"].to<JsonArray>();
  for (auto* p : store::allSlotPartitions()) {
    JsonObject o = slots.add<JsonObject>();
    o["label"] = p->label;
    o["size"] = p->size;
    o["used"] = store::slotReferenced(p->label);
  }
  d["store"]["total"] = store::totalBytes();
  d["store"]["used"] = store::usedBytes();
  d["drive"]["free"] = drive::freeBytes();
  sendJson(d);
}

// Requests without the header get a 403 (see the top of this file).
static bool allowed() {
  if (s_server.header("X-MeshBoot") == "1") return true;
  s_server.send(403, "application/json", "{\"ok\":false,\"message\":\"Missing X-MeshBoot header.\"}");
  return false;
}

static void handleUploadChunk() {
  HTTPUpload& up = s_server.upload();
  switch (up.status) {
    case UPLOAD_FILE_START:
      s_upFailed = false;
      if (s_server.header("X-MeshBoot") != "1") {  // refused in handleUploadDone
        s_upFailed = true;
        s_upOpen = false;
        break;
      }
      s_upName = up.filename;
      f_unlink(drive::path(kUploadTmp).c_str());
      s_upOpen = f_open(&s_upFile, drive::path(kUploadTmp).c_str(), FA_CREATE_ALWAYS | FA_WRITE) == FR_OK;
      s_upFailed = !s_upOpen;
      ui::message("Wi-Fi mode", "Receiving", s_upName);
      break;
    case UPLOAD_FILE_WRITE:
      if (s_upOpen) {
        UINT w = 0;
        if (f_write(&s_upFile, up.buf, up.currentSize, &w) != FR_OK || w != up.currentSize) {
          s_upFailed = true;
          f_close(&s_upFile);
          s_upOpen = false;
        }
      }
      break;
    case UPLOAD_FILE_END:
    case UPLOAD_FILE_ABORTED:
      if (s_upOpen) f_close(&s_upFile);
      s_upOpen = false;
      if (up.status == UPLOAD_FILE_ABORTED) s_upFailed = true;
      drive::flush();
      break;
  }
}

static void progressUi(const char* stage, int pct) { ui::progress("Installing", stage, pct); }

static void handleUploadDone() {
  if (!allowed()) return;
  if (s_upFailed || !drive::exists(kUploadTmp)) {
    f_unlink(drive::path(kUploadTmp).c_str());
    idleScreen();
    reply(false, "The upload didn't finish. The file may be larger than the free space on the "
                 "device (" + String(drive::freeBytes() / 1024) + " KB).");
    return;
  }
  InstallRequest req;
  req.isNew = s_server.arg("mode") != "update";
  req.profile = s_server.arg("profile");
  req.name = s_server.arg("name");
  req.force = s_server.arg("force") == "1";
  req.sourceName = s_upName;
  InstallResult r;
  {
    drive::FileSource src(kUploadTmp);
    r = src.ok() ? installer::install(src, req, progressUi)
                 : InstallResult{false, "Could not read the uploaded file.", ""};
  }
  f_unlink(drive::path(kUploadTmp).c_str());
  drive::flush();
  idleScreen(r.ok ? "Installed OK" : "Install failed");
  reply(r.ok, r.message, r.profileId);
}

static Profile* argProfile() {
  Profile* p = store::findProfile(s_server.arg("profile"));
  if (!p) reply(false, "No profile called \"" + s_server.arg("profile") + "\".");
  return p;
}

static void handleCreate() {
  if (!allowed()) return;
  InstallResult r = installer::newProfileFromSlot(s_server.arg("slot"), s_server.arg("name"));
  reply(r.ok, r.message, r.profileId);
}

static void handleRename() {
  if (!allowed()) return;
  Profile* p = argProfile();
  if (!p) return;
  String name = store::sanitizeName(s_server.arg("name"));
  if (name.isEmpty()) return reply(false, "Enter a name.");
  String old = p->name;
  p->name = store::uniqueName(name, p->id);
  if (!store::saveProfile(*p)) {
    p->name = old;
    return reply(false, "Couldn't save the new name: the profile storage is full.");
  }
  reply(true, "Renamed \"" + old + "\" to \"" + p->name + "\".", p->id);
}

static void handleDefault() {
  if (!allowed()) return;
  Profile* p = argProfile();
  if (!p) return;
  store::state().last = p->id;
  if (!store::saveState()) return reply(false, "Couldn't save: the profile storage is full.");
  reply(true, "\"" + p->name + "\" now starts at power-on.", p->id);
}

static void handleBluetooth() {
  if (!allowed()) return;
  Profile* p = argProfile();
  if (!p) return;
  FwInfo* fw = store::slotInfo(p->slot);
  if (!fw || fw->bt <= 0) return reply(false, "This firmware's Bluetooth address can't be changed.");
  const uint8_t old = p->bt;
  p->bt = 0;
  if (s_server.arg("own") == "1")
    btaddr::assign(*p);
  else
    p->bt = btaddr::STOCK;
  if (!store::saveProfile(*p)) {
    p->bt = old;
    return reply(false, "Couldn't save: the profile storage is full.");
  }
  String msg = btaddr::numberOf(*p) == btaddr::STOCK
                   ? "\"" + p->name + "\" now uses the stock Bluetooth address."
                   : "\"" + p->name + "\" now has its own Bluetooth address. Pair it with your phone as a new device.";
  if (p->family == "rnode") msg += " Set the firmware hash again with rnodeconf.";
  reply(true, msg, p->id);
}

static void handleDelete() {
  if (!allowed()) return;
  Profile* p = argProfile();
  if (!p) return;
  String name = p->name;
  store::deleteProfile(p->id);
  reply(true, "Deleted \"" + name + "\" and its saved data.");
}

static void handleBoot() {
  if (!allowed()) return;
  Profile* p = argProfile();
  if (!p) return;
  String why = launcher::cantStart(*p);
  if (why.length()) return reply(false, why);
  s_bootRequest = p->id;
  reply(true, "Starting \"" + p->name + "\".", p->id);
}

static void handleExit() {
  if (!allowed()) return;
  s_exit = true;
  reply(true, "Leaving Wi-Fi mode.");
}

// ---------------------------------------------------------------------------

void run() {
  ui::message("Wi-Fi mode", "Starting hotspot...");
  if (!usbmode::freshDrive()) {
    ui::longText("Wi-Fi mode", "The drive partition is missing. Re-run update.sh bootstrap.");
    launcher::restartToLauncher();
  }

  uint8_t mac[6];
  WiFi.macAddress(mac);
  char suffix[8];
  snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
  s_ssid = String(AP_SSID_PREFIX) + suffix;
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  // A password stored in the board descriptor is used as it is
  // (update.sh wifi-password). Otherwise the launcher makes a fresh one for
  // this session, from an alphabet without look-alikes and with the radio on
  // so esp_random() is a true RNG. A board with no display can't show one,
  // so it falls back to the documented default rather than a secret nobody
  // can read.
  static const char* kAlpha = "abcdefghjkmnpqrstuvwxyz23456789";
  s_pass = board::wifiPassword();
  if (s_pass.isEmpty()) {
    if (ui::headless()) {
      s_pass = AP_FALLBACK_PASSWORD;
      log_w("no Wi-Fi password in the board descriptor: using the default");
    } else {
      for (int i = 0; i < 8; i++) s_pass += kAlpha[esp_random() % 31];
    }
  }
  WiFi.softAP(s_ssid.c_str(), s_pass.c_str());
  static const char* kHeaders[] = {"X-MeshBoot"};
  s_server.collectHeaders(kHeaders, 1);

  s_server.on("/", HTTP_GET, [] { s_server.send_P(200, "text/html", WEB_PAGE); });
  s_server.on("/api/state", HTTP_GET, handleState);
  s_server.on("/api/upload", HTTP_POST, handleUploadDone, handleUploadChunk);
  s_server.on("/api/create", HTTP_POST, handleCreate);
  s_server.on("/api/rename", HTTP_POST, handleRename);
  s_server.on("/api/default", HTTP_POST, handleDefault);
  s_server.on("/api/bluetooth", HTTP_POST, handleBluetooth);
  s_server.on("/api/delete", HTTP_POST, handleDelete);
  s_server.on("/api/boot", HTTP_POST, handleBoot);
  s_server.on("/api/exit", HTTP_POST, handleExit);
  s_server.onNotFound([] { s_server.send(404, "text/plain", "Not found"); });
  s_server.begin();

  idleScreen();
  ui::waitRelease();
  uint32_t doneAt = 0;
  for (;;) {
    s_server.handleClient();
    if ((s_bootRequest.length() || s_exit) && !doneAt) doneAt = millis();
    if (doneAt && millis() - doneAt > 500) break;  // let the reply reach the browser
    if (ui::poll() == ui::Btn::Long) break;
    delay(2);
  }
  s_server.stop();
  WiFi.softAPdisconnect(true);
  drive::unmount();
  // Restart for a clean slate (Wi-Fi off, NVS untouched) before booting.
  launcher::restartToLauncher(s_bootRequest);
}

}  // namespace webmode
