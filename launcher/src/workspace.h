#pragma once
// The "workspace" is the set of data partitions that firmware uses as its own
// storage (nvs, spiffs, and any other data partition the launcher doesn't
// own). Only one profile's data can live there at a time, so the launcher
// saves the workspace into that profile's folder in lstore after a session
// ("check-in"), and copies the next profile's saved data back in before
// booting it ("check-out").
//
// Snapshots are sparse: erased (all 0xFF) 256-byte pages are not stored, so a
// mostly-empty filesystem usually costs tens of KB. That granularity matters
// for SPIFFS (MeshCore), which writes a few bytes into every 4 KB block when
// it formats.

#include <Arduino.h>
#include <esp_partition.h>
#include <functional>
#include <vector>

namespace ws {

using Progress = std::function<void(int pct)>;

// Called very early (static constructor) to grab a pristine copy of the NVS
// partition(s) before the Arduino core initialises NVS for the launcher.
void capturePristineNvs();
void releasePristine();

// All swappable data partitions, in partition-table order.
std::vector<const esp_partition_t*> partitions();

// Save partition `p` into `path` (sparse image). For LittleFS partitions only
// the filesystem's live blocks are kept (after checking that the filesystem
// still reads back without the dropped blocks); for SPIFFS, pages it has
// deleted are left out; otherwise every non-empty page is kept. If the file already holds this exact, complete snapshot it is left
// alone. The old file is replaced in place (no temporary copy), so the caller
// must keep the workspace intact until save() succeeds. Returns false on error.
bool save(const esp_partition_t* p, const String& path, const Progress& cb = nullptr);

// Restore `path` into `p`. The whole snapshot is checked against its SHA-256
// before the partition is touched; a damaged file leaves it as it was.
// A missing file means "blank" (the partition is erased so the firmware
// starts fresh) unless `mustExist` is set, in which case it is an error.
bool restore(const esp_partition_t* p, const String& path, bool mustExist,
             const Progress& cb = nullptr);

// Why the last save() or restore() failed ("storage full", ...).
String lastError();

// File name used for a partition inside a profile folder.
String snapshotName(const esp_partition_t* p);

}  // namespace ws
