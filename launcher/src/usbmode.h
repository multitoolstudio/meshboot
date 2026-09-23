#pragma once
namespace usbmode {
// Expose the drive over USB, wait for eject (or a long press), apply the
// user's changes, show the results and restart into the launcher menu.
[[noreturn]] void run();

// Format the drive and mount it, keeping the last RESULTS.TXT. Used at the
// start of every USB and Wi-Fi session.
bool freshDrive();
#ifdef MESHBOOT_SELFTEST
void selfTest(const char* srcSlot);
#endif
}
