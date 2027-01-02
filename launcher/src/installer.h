#pragma once
// Every firmware install goes through here, whether it came from the USB
// drive, the web page, or update.sh. The rules:
//
//  * The file must be an ESP32-S3 app image. A merged "factory" image
//    (bootloader + partition table + app) is accepted too; the app is
//    extracted from it automatically.
//  * The image is fingerprinted to a firmware family (Meshtastic, MeshCore,
//    RNode, or unknown).
//  * Updating a profile requires the same family. Known-family mismatches are
//    always refused, because the saved data would not be understood by the
//    other firmware. "force" only overrides unknown/custom families.
//  * Identical images are stored once and shared between profiles.
//  * An update goes into a free slot when one exists, so the old firmware
//    stays intact until the new one has been written and verified.
//  * The image is written as it is. Its Bluetooth address is changed when a
//    profile starts (btaddr.h).

#include <Arduino.h>
#include <esp_partition.h>
#include <functional>

struct ImageSource {
  virtual ~ImageSource() = default;
  virtual uint32_t size() = 0;
  virtual bool read(uint32_t offset, uint8_t* buf, uint32_t len) = 0;
};

struct PartitionSource : ImageSource {
  explicit PartitionSource(const esp_partition_t* p) : part(p) {}
  uint32_t size() override { return part->size; }
  bool read(uint32_t off, uint8_t* buf, uint32_t len) override {
    return esp_partition_read(part, off, buf, len) == ESP_OK;
  }
  const esp_partition_t* part;
};

struct ImageInfo {
  bool ok = false;
  String error;
  uint32_t offset = 0;   // where the app image starts inside the source
  uint32_t length = 0;   // exact app image length (incl. checksum/hash)
  bool merged = false;
  bool isLauncher = false;
  uint8_t flashMode = 2;  // image header: 0 QIO, 1 QOUT, 2 DIO, 3 DOUT
  String version, project, idf;
  String family = "unknown";
  String sha;            // hex SHA-256 of the app image bytes, as published
  int32_t bt = 0;        // where its Bluetooth address is set, see btaddr.h
};

struct InstallRequest {
  bool isNew = true;
  String profile;        // id or name, for updates
  String name;           // for new profiles (may be empty)
  String sourceName;     // original file name, for display
  bool force = false;
};

struct InstallResult {
  bool ok = false;
  String message;
  String profileId;
};

namespace installer {

using Progress = std::function<void(const char* stage, int pct)>;

bool inspect(ImageSource& src, ImageInfo& info, const Progress& cb = nullptr);
InstallResult install(ImageSource& src, const InstallRequest& req, const Progress& cb = nullptr);

// Create a new profile that reuses firmware already in a slot.
InstallResult newProfileFromSlot(const String& slotLabel, const String& name);

// First start after a fresh install: turn firmware that update.sh already
// wrote into the slots into profiles. The first one also takes ownership of
// whatever is in the workspace (e.g. an imported Meshtastic identity).
// Returns the number of profiles created.
int adoptExisting();

// Boot-time check that each slot still contains what the metadata says.
// Profiles whose firmware changed family or vanished are blocked.
void reconcileSlots(const Progress& cb = nullptr);

String shaOfPartition(const esp_partition_t* p, uint32_t length);

}  // namespace installer
