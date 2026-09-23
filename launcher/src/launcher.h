#pragma once
#include <Arduino.h>

#include "store.h"

namespace launcher {

// Save the data of the profile that ran last (if any) into lstore.
// Returns false if it could not be saved (store full / flash error).
bool checkIn();
String checkInError();  // why the last checkIn() failed

// Leaves a breadcrumb in RTC memory, which survives a reset: if the launcher
// crashes, the notice on the next start says what it was doing. Labels are
// short (23 characters); set one before anything slow.
void mark(const char* what);
const char* lastMark();  // what was being done before the last reset, "" if unknown

// Why a profile can't be started right now ("" if it can).
String cantStart(const Profile& p);

// Load a profile's data into the workspace and reboot into its firmware.
// Only returns on failure, with a message for the user.
String bootProfile(const String& idOrName);

// Reboot back into the launcher (not into firmware). If `bootId` is given the
// launcher boots that profile straight away after the restart; otherwise it
// shows the menu without the autoboot countdown.
[[noreturn]] void restartToLauncher(const String& bootId = "");

// One-shot flags passed across restartToLauncher().
bool takeSkipAutoboot();
String takeBootRequest();

}  // namespace launcher
