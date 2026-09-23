#pragma once
// What the launcher knows about the board it runs on. One launcher binary
// serves every ESP32-S3 board: the board-specific part is a small JSON
// descriptor (boards/*.json in the repo) that update.sh writes into the last
// 4 KB of the launcher's own partition. Without a valid descriptor, or if the
// descriptor doesn't fit the chip, the launcher runs headless and touches no
// pin except the boot button (GPIO0, an input).
#include <Arduino.h>

namespace board {

struct Display {
  String type;          // "ssd1306", "sh1106" or "" (none)
  int sda = -1, scl = -1, rst = -1;
  uint8_t addr = 0x3C;  // 7-bit I2C address
};

// Call first thing: reads the chip's eFuses and the descriptor, and drives
// the descriptor's power pins (radio/PA off, display power on...).
void begin();

const char* name();        // "T-Beam 1W", or "ESP32-S3 board" without a descriptor
const char* buttonName();  // "BOOT", "PRG"...
int buttonPin();
const Display& display();

// Why the descriptor wasn't used ("" if it was).
const String& problem();

// Hotspot password for boards without a display (written by update.sh).
const String& wifiPassword();

// If a firmware file name names a board and it isn't this one, returns a
// warning for the user ("" otherwise, and always "" without a descriptor).
String fileNameWarning(const String& fileName);

}  // namespace board
