#include "store.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <esp_random.h>

#include <algorithm>

#include "config.h"

static bool contains(const std::vector<String>& v, const String& s) {
  for (auto& x : v)
    if (x == s || x == "*") return true;
  return false;
}
bool Profile::hasSaved(const String& label) const { return contains(saved, label); }
bool LauncherState::isUnsaved(const String& label) const { return contains(unsaved, label); }

namespace store {

static LauncherState s_state;
static std::vector<Profile> s_profiles;
static std::vector<FwInfo> s_slots;

LauncherState& state() { return s_state; }
std::vector<Profile>& profiles() { return s_profiles; }
std::vector<FwInfo>& slots() { return s_slots; }

// ---------------------------------------------------------------------------

bool mount(bool formatIfNeeded) {
  return LittleFS.begin(formatIfNeeded, STORE_MOUNT, 10, STORE_LABEL);
}

static bool writeJsonAtomic(const String& path, JsonDocument& doc) {
  String tmp = path + ".tmp";
  File f = LittleFS.open(tmp, "w", true);
  if (!f) return false;
  size_t n = serializeJson(doc, f);
  f.close();
  // A full store shows up as a short file, not as an error from the calls
  // above; it must never replace a good one.
  File chk = LittleFS.open(tmp, "r");
  const bool whole = n > 0 && n == measureJson(doc) && chk && chk.size() == n;
  if (chk) chk.close();
  if (!whole) {
    LittleFS.remove(tmp);
    return false;
  }
  if (!LittleFS.rename(tmp, path)) {
    LittleFS.remove(tmp);
    return false;
  }
  return true;
}

static bool readJson(const String& path, JsonDocument& doc) {
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  return !e;
}

String profileDir(const String& id) { return "/profiles/" + id; }

bool saveState() {
  JsonDocument d;
  d["session"] = s_state.session;
  d["loaded"] = s_state.loaded;
  d["last"] = s_state.last;
  JsonArray u = d["unsaved"].to<JsonArray>();
  for (auto& l : s_state.unsaved) u.add(l);
  d["boots"] = s_state.bootCounter;
  d["btNext"] = s_state.btNext;
  return writeJsonAtomic("/state.json", d);
}

bool saveSlots() {
  JsonDocument d;
  JsonArray a = d["slots"].to<JsonArray>();
  for (auto& s : s_slots) {
    JsonObject o = a.add<JsonObject>();
    o["slot"] = s.slot;
    o["sha"] = s.sha;
    o["length"] = s.length;
    o["family"] = s.family;
    o["version"] = s.version;
    o["project"] = s.project;
    o["source"] = s.source;
    if (s.bt != -1) o["bt"] = s.bt;
  }
  return writeJsonAtomic("/slots.json", d);
}

bool saveProfile(const Profile& p) {
  LittleFS.mkdir("/profiles");
  LittleFS.mkdir(profileDir(p.id));
  JsonDocument d;
  d["id"] = p.id;
  d["name"] = p.name;
  d["family"] = p.family;
  d["slot"] = p.slot;
  d["created"] = p.created;
  d["lastUsed"] = p.lastUsed;
  d["bt"] = p.bt;
  d["blocked"] = p.blocked;
  d["note"] = p.note;
  JsonArray sv = d["saved"].to<JsonArray>();
  for (auto& l : p.saved) sv.add(l);
  return writeJsonAtomic(profileDir(p.id) + "/profile.json", d);
}

bool load() {
  s_profiles.clear();
  s_slots.clear();
  s_state = LauncherState();

  JsonDocument d;
  if (readJson("/state.json", d)) {
    s_state.session = d["session"] | "";
    s_state.loaded = d["loaded"] | "";
    s_state.last = d["last"] | "";
    if (d["unsaved"].is<bool>()) {  // written by 0.9.4 and older
      if (d["unsaved"].as<bool>()) s_state.unsaved = {"*"};
    } else {
      for (JsonVariant v : d["unsaved"].as<JsonArray>()) s_state.unsaved.push_back(v.as<String>());
    }
    s_state.bootCounter = d["boots"] | 0;
    s_state.btNext = d["btNext"] | 0;
  }

  d.clear();
  if (readJson("/slots.json", d)) {
    for (JsonObject o : d["slots"].as<JsonArray>()) {
      FwInfo s;
      s.slot = o["slot"] | "";
      s.sha = o["sha"] | "";
      s.length = o["length"] | 0;
      s.family = o["family"] | "unknown";
      s.version = o["version"] | "";
      s.project = o["project"] | "";
      s.source = o["source"] | "";
      s.bt = o["bt"] | -1;
      if (s.slot.length()) s_slots.push_back(s);
    }
  }

  File dir = LittleFS.open("/profiles");
  if (dir && dir.isDirectory()) {
    for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
      if (!e.isDirectory()) continue;
      String id = e.name();
      int slash = id.lastIndexOf('/');
      if (slash >= 0) id = id.substring(slash + 1);
      JsonDocument pd;
      if (!readJson(profileDir(id) + "/profile.json", pd)) continue;
      Profile p;
      p.id = pd["id"] | id;
      p.name = pd["name"] | id;
      p.family = pd["family"] | "unknown";
      p.slot = pd["slot"] | "";
      p.created = pd["created"] | 0;
      p.lastUsed = pd["lastUsed"] | 0;
      p.bt = pd["bt"] | 0;
      p.blocked = pd["blocked"] | false;
      p.note = pd["note"] | "";
      for (JsonVariant v : pd["saved"].as<JsonArray>()) p.saved.push_back(v.as<String>());
      s_profiles.push_back(p);
    }
  }
  // Stable order: oldest first, so the menu doesn't jump around.
  std::sort(s_profiles.begin(), s_profiles.end(),
            [](const Profile& a, const Profile& b) { return a.created < b.created; });
  return true;
}

// ---------------------------------------------------------------------------

Profile* findProfile(const String& key) {
  if (!key.length()) return nullptr;
  for (auto& p : s_profiles)
    if (p.id == key) return &p;
  for (auto& p : s_profiles)
    if (p.name.equalsIgnoreCase(key)) return &p;
  return nullptr;
}

FwInfo* slotInfo(const String& label) {
  for (auto& s : s_slots)
    if (s.slot == label) return &s;
  return nullptr;
}

std::vector<const esp_partition_t*> allSlotPartitions() {
  std::vector<const esp_partition_t*> out;
  esp_partition_iterator_t it =
      esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it) {
    const esp_partition_t* p = esp_partition_get(it);
    if (p->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MIN &&
        p->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX)
      out.push_back(p);
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);
  return out;
}

const esp_partition_t* slotPartition(const String& label) {
  for (auto* p : allSlotPartitions())
    if (label == p->label) return p;
  return nullptr;
}

String newId() {
  for (;;) {
    char buf[9];
    snprintf(buf, sizeof(buf), "%08lx", (unsigned long)esp_random());
    if (!findProfile(buf)) return String(buf);
  }
}

String sanitizeName(const String& in) {
  String out;
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if ((uint8_t)c < 32 || c == 127 || strchr("\\/:*?\"<>|", c)) continue;  // UTF-8 is fine
    out += c;
  }
  out.trim();
  while (out.endsWith(".")) out.remove(out.length() - 1);  // FAT dislikes these
  if (out.length() > MAX_NAME_LEN) {  // cut on a character boundary
    size_t n = MAX_NAME_LEN;
    while (n > 0 && ((uint8_t)out[n] & 0xC0) == 0x80) n--;
    out = out.substring(0, n);
  }
  out.trim();
  return out;
}

String uniqueName(const String& wanted, const String& ignoreId) {
  String base = sanitizeName(wanted);
  if (!base.length()) base = "Profile";
  auto taken = [&](const String& n) {
    for (auto& p : s_profiles)
      if (p.id != ignoreId && p.name.equalsIgnoreCase(n)) return true;
    return false;
  };
  if (!taken(base)) return base;
  for (int i = 2; i < 100; i++) {
    String n = base + " " + String(i);
    if (!taken(n)) return n;
  }
  return base + " " + newId();
}

String familyLabel(const String& f) {
  if (f == "meshtastic") return "Meshtastic";
  if (f == "meshcore") return "MeshCore";
  if (f == "rnode") return "RNode";
  return "Custom";
}

bool slotReferenced(const String& label, const String& exceptId) {
  for (auto& p : s_profiles)
    if (p.id != exceptId && p.slot == label) return true;
  return false;
}

void gcSlots() {
  bool changed = false;
  for (size_t i = 0; i < s_slots.size();) {
    if (!slotReferenced(s_slots[i].slot)) {
      s_slots.erase(s_slots.begin() + i);
      changed = true;
    } else {
      i++;
    }
  }
  if (changed) saveSlots();
}

static void removeTree(const String& path) {
  File dir = LittleFS.open(path);
  if (!dir) return;
  if (dir.isDirectory()) {
    std::vector<String> kids;
    for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
      String n = e.name();
      int slash = n.lastIndexOf('/');
      if (slash >= 0) n = n.substring(slash + 1);
      kids.push_back(path + "/" + n);
    }
    dir.close();
    for (auto& k : kids) removeTree(k);
    LittleFS.rmdir(path);
  } else {
    dir.close();
    LittleFS.remove(path);
  }
}

bool deleteProfile(const String& id) {
  for (size_t i = 0; i < s_profiles.size(); i++) {
    if (s_profiles[i].id != id) continue;
    removeTree(profileDir(id));
    s_profiles.erase(s_profiles.begin() + i);
    if (s_state.loaded == id) {
      s_state.loaded = "";  // workspace now holds a deleted identity
      s_state.unsaved.clear();
    }
    if (s_state.session == id) s_state.session = "";
    if (s_state.last == id) s_state.last = s_profiles.empty() ? "" : s_profiles[0].id;
    saveState();
    gcSlots();
    return true;
  }
  return false;
}

size_t profileBytes(const String& id) {
  size_t total = 0;
  File dir = LittleFS.open(profileDir(id));
  if (!dir || !dir.isDirectory()) return 0;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile())
    if (!e.isDirectory()) total += e.size();
  return total;
}

size_t totalBytes() { return LittleFS.totalBytes(); }
size_t usedBytes() { return LittleFS.usedBytes(); }

}  // namespace store
