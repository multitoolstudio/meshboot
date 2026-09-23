#pragma once
// The "drive" partition is a plain FAT volume with 512-byte sectors, so any
// computer can mount it over USB. The launcher uses it for two things:
//   * the USB drive the user sees in USB mode (folders = profiles)
//   * staging uploads from the web page before they are installed
//
// Nothing irreplaceable lives here: profiles and their data are in lstore.
// If the volume gets damaged (e.g. unplugged mid-copy), the launcher reformats
// it and rebuilds the folders.
//
// There is no wear levelling. The drive is only written when the user copies
// files, so wear is negligible; unchanged sectors are never re-erased.

#include <Arduino.h>
#include "ff.h"
#include "installer.h"

namespace drive {

bool begin();                       // find the partition, set up the cache
uint32_t sectorCount();             // 512-byte sectors

// Raw access (used by USB mass storage and by FatFs).
bool readBytes(uint32_t addr, uint8_t* buf, uint32_t len);
bool writeBytes(uint32_t addr, const uint8_t* buf, uint32_t len);
void flush();
void flushIfIdle(uint32_t idleMs);

// FatFs access for the launcher itself. Never mount while USB is exposing it.
bool mount();                       // formats if the volume is unreadable
void unmount();
bool format();
String path(const String& p);       // "/NEW/x.bin" -> "0:/NEW/x.bin"

// Helpers on top of FatFs.
bool exists(const String& p);
bool writeText(const String& p, const String& text);  // only writes if changed
String readText(const String& p, size_t max = 256);
bool removeTree(const String& p);
uint32_t freeBytes();

// A file on the drive as an installer source.
struct FileSource : ImageSource {
  explicit FileSource(const String& p);
  ~FileSource() override;
  bool ok() const { return opened; }
  uint32_t size() override;
  bool read(uint32_t off, uint8_t* buf, uint32_t len) override;
  FIL* fil = nullptr;  // heap: a FIL holds a 4 KB buffer
  bool opened = false;
};

}  // namespace drive
