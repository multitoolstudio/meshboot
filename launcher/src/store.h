#pragma once
// Launcher metadata, kept in the "lstore" LittleFS partition:
//
//   /lstore/state.json               which profile is in the workspace, etc.
//   /lstore/slots.json               what firmware image is in each slot
//   /lstore/profiles/<id>/profile.json
//   /lstore/profiles/<id>/<partition>.img   saved workspace data (identity)
//
// A *profile* is an identity: a name, a firmware family, the slot holding its
// firmware, and its saved data. Several profiles can share one firmware slot
// (same image, different identities). A slot that no profile references is
// free and gets reused.

#include <Arduino.h>
#include <esp_partition.h>
#include <vector>

struct FwInfo {
  String slot;       // partition label
  String sha;        // hex SHA-256 of the image bytes
  uint32_t length = 0;
  String family;     // "meshtastic", "meshcore", "rnode", "unknown"
  String version;    // from the image's app descriptor
  String project;    // from the image's app descriptor
  String source;     // original file name
  int32_t bt = -1;   // where its Bluetooth address is set, see btaddr.h
};

struct Profile {
  String id;         // 8 hex chars, never changes
  String name;       // user-visible, unique (case-insensitive)
  String family;
  String slot;       // firmware slot label
  uint32_t created = 0;
  uint32_t lastUsed = 0;
  uint8_t bt = 0;    // Bluetooth address number (btaddr.h), 0 = none given
  bool blocked = false;   // firmware missing/changed; won't boot until fixed
  String note;            // why it's blocked, or other info
  std::vector<String> saved;  // partitions with a saved snapshot (a missing one is an error)
  bool hasSaved(const String& label) const;
};

struct LauncherState {
  String session;    // profile booted last; its data is live in the workspace
  String loaded;     // profile whose data is currently in the workspace
  String last;       // default for the autoboot countdown
  // Partitions whose last save failed: for them, the workspace holds the only
  // up-to-date copy of `loaded`'s data. "*" means all of them.
  std::vector<String> unsaved;
  uint32_t bootCounter = 0;
  uint8_t btNext = 0;  // which Bluetooth address number to give out next
  bool isUnsaved(const String& label) const;
  bool anyUnsaved() const { return !unsaved.empty(); }
};

namespace store {

bool mount(bool formatIfNeeded);
bool load();
bool saveState();
bool saveSlots();
bool saveProfile(const Profile& p);

LauncherState& state();
std::vector<Profile>& profiles();
std::vector<FwInfo>& slots();  // metadata only for occupied slots

Profile* findProfile(const String& idOrName);
FwInfo* slotInfo(const String& label);
const esp_partition_t* slotPartition(const String& label);
std::vector<const esp_partition_t*> allSlotPartitions();

String profileDir(const String& id);
String newId();
String uniqueName(const String& wanted, const String& ignoreId = "");
String sanitizeName(const String& in);
String familyLabel(const String& family);

bool slotReferenced(const String& label, const String& exceptProfileId = "");
void gcSlots();  // drop metadata for slots no profile uses

bool deleteProfile(const String& id);

size_t profileBytes(const String& id);  // saved data of one profile
size_t totalBytes();
size_t usedBytes();

}  // namespace store
