#pragma once
// One Bluetooth address per profile, so that a phone pairs once with each of
// them and switching profiles doesn't need a "forget device".
//
// A phone keeps one pairing, and one cached list of services, per address. The
// ESP32-S3 has one address: every firmware uses the chip's own plus one. That
// "plus one" is a single instruction in ESP-IDF's esp_read_mac(), compiled into
// every firmware with Bluetooth. MeshBoot changes its constant to 1..15 in the
// installed copy, and the image's checksum and SHA-256 with it. The file the
// user downloaded, and everything else in the image, stays as it is.
//
// Node identities don't depend on that address: Meshtastic derives its node
// number from the chip's own address, MeshCore from its key. RNode does hash
// its firmware and its Bluetooth address, so an RNode profile keeps the number
// it was set up with.
//
// Everything the launcher records about an image (FwInfo::sha) is about the
// stock image, whatever number the slot has at the moment.

#include <Arduino.h>
#include <esp_partition.h>
#include <functional>

#include "store.h"

struct ImageSource;

namespace btaddr {

constexpr uint8_t STOCK = 1;
constexpr uint8_t MAX_NUMBER = 15;  // what the instruction can hold

// FwInfo::bt is the offset of the instruction in the image, or one of these
constexpr int32_t NO_BLUETOOTH = 0;
constexpr int32_t NOT_LOOKED = -1;  // recorded by a launcher before 1.1.0
constexpr int32_t NOT_FOUND = -2;   // has Bluetooth, but not this instruction

constexpr size_t PATTERN = 21;  // bytes of code find() needs to see together

// Offset in `buf` of the instruction's constant, or -1. Starts at `from`.
int find(const uint8_t* buf, size_t len, size_t from);

// SHA-256 (hex) of the stock version of an image that may have been patched.
// `bt` as in FwInfo.
String stockSha(ImageSource& src, uint32_t offset, uint32_t length, int32_t bt);
String stockSha(const FwInfo& fw);  // of what is in its slot

// Give the firmware in a slot this number. Safe to interrupt.
bool apply(const FwInfo& fw, uint8_t number, String& err);

// Finish an apply() that lost power halfway. Call before looking at the slots.
void recover();

// Give a profile a number of its own if its firmware has Bluetooth and it has
// none yet. Doesn't save it.
void assign(Profile& p);

// First start after an update from a launcher without this: look at the
// installed firmware and give every profile a number.
void migrate();

// The number this profile's firmware has to run with
uint8_t numberOf(const Profile& p);

}  // namespace btaddr
