#include "board.h"

#include <ArduinoJson.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_partition.h>

#include <vector>

namespace board {

static constexpr uint32_t BLOB = 4096;  // last sector of the factory partition

static bool s_octal = false;
static String s_name = "ESP32-S3 board", s_button = "BOOT", s_problem, s_wifi;
static int s_buttonPin = 0;
static Display s_display;
static std::vector<String> s_match, s_reject;

const char* name() { return s_name.c_str(); }
const char* buttonName() { return s_button.c_str(); }
int buttonPin() { return s_buttonPin; }
const Display& display() { return s_display; }
const String& problem() { return s_problem; }
const String& wifiPassword() { return s_wifi; }

// zlib's CRC-32, as written by update.sh.
static uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFF;
  while (n--) {
    c ^= *p++;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

static bool gpioExists(int pin) { return pin >= 0 && pin <= 48 && !(pin > 21 && pin < 26); }

// Pins the launcher may drive on this chip, whatever a descriptor says.
static bool outputOk(int pin) {
  if (!gpioExists(pin)) return false;
  if (pin >= 26 && pin <= 32) return false;              // SPI flash / in-package PSRAM
  if (s_octal && pin >= 33 && pin <= 37) return false;   // octal PSRAM
  if (pin == 19 || pin == 20) return false;              // USB D-/D+ (USB drive mode)
  return true;
}

// Checks a parsed descriptor against the chip; only applies it if all of it
// fits. Returns why not, or "".
static String apply(JsonDocument& d) {
  if (String(d["chip"] | "") != "esp32s3") return "descriptor is for a different chip";
  String psram = d["psram"] | "any";
  if (psram == "octal" && !s_octal) return "descriptor expects octal PSRAM, chip has none";
  if ((psram == "quad" || psram == "none") && s_octal)
    return "chip has octal PSRAM, descriptor doesn't expect it";

  int button = d["button"]["pin"] | 0;
  if (!gpioExists(button) || (button >= 26 && button <= 32)) return "invalid button pin";
  JsonObject disp = d["display"];
  int dpins[] = {disp["sda"] | -1, disp["scl"] | -1, disp["rst"] | -1};
  bool hasDisplay = !disp.isNull();
  for (int i = 0; i < 3; i++)
    if (hasDisplay && (dpins[i] >= 0 || i < 2) && !outputOk(dpins[i]))
      return "display pin " + String(dpins[i]) + " can't be used on this chip";
  for (JsonObject p : d["power"].as<JsonArray>())
    if (!outputOk(p["pin"] | -1)) return "power pin " + String(p["pin"] | -1) + " can't be used";

  // All good: take it.
  s_name = d["name"] | "ESP32-S3 board";
  s_button = d["button"]["name"] | "BOOT";
  s_buttonPin = button;
  if (hasDisplay) {
    s_display.type = disp["type"] | "";
    s_display.sda = dpins[0];
    s_display.scl = dpins[1];
    s_display.rst = dpins[2];
    s_display.addr = disp["addr"] | 0x3C;
  }
  String pw = d["wifi_password"] | "";
  if (pw.length() >= 8) s_wifi = pw;
  for (JsonVariant v : d["match"].as<JsonArray>()) s_match.push_back(v.as<String>());
  for (JsonVariant v : d["reject"].as<JsonArray>()) s_reject.push_back(v.as<String>());
  // Power pins: radio/PA and fan off, display power on, as the board needs.
  bool any = false;
  for (JsonObject p : d["power"].as<JsonArray>()) {
    pinMode(p["pin"].as<int>(), OUTPUT);
    digitalWrite(p["pin"].as<int>(), (p["level"] | 0) ? HIGH : LOW);
    any = true;
  }
  if (any) delay(50);
  return "";
}

static String load() {
  const esp_partition_t* f =
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  uint8_t* buf = static_cast<uint8_t*>(malloc(BLOB));
  String why;
  if (!f || !buf || esp_partition_read(f, f->size - BLOB, buf, BLOB) != ESP_OK) {
    why = "can't read the board descriptor";
  } else {
    uint32_t len, crc;
    memcpy(&len, buf + 4, 4);
    if (memcmp(buf, "MBBD", 4) != 0) {
      why = "no board descriptor";
    } else if (len > BLOB - 12 || (memcpy(&crc, buf + 8 + len, 4), crc != crc32(buf + 8, len))) {
      why = "board descriptor is damaged";
    } else {
      JsonDocument d;
      why = deserializeJson(d, reinterpret_cast<const char*>(buf + 8), len)
                ? String("board descriptor is unreadable")
                : apply(d);
    }
  }
  free(buf);
  return why;
}

void begin() {
  uint8_t cap = 0;  // PSRAM_CAP: 0 none, 1 = 8 MB (octal), 2 = 2 MB (quad), 3 = 16 MB (octal)
  esp_efuse_read_field_blob(ESP_EFUSE_PSRAM_CAP, &cap, 2);
  s_octal = cap == 1 || cap == 3;
  s_problem = load();
  if (s_problem.length()) log_w("headless: %s", s_problem.c_str());
}

// Board names as they appear in Meshtastic, MeshCore and RNode file names,
// lower case with punctuation removed ("LilyGo_TBeam_1W" -> "lilygotbeam1w").
static const char* const kBoards[] = {"heltec", "tbeam", "tlora", "tdeck", "t3s3", "techo",
                                      "rak", "xiao", "station", "tracker"};

String fileNameWarning(const String& fileName) {
  if (s_match.empty()) return "";
  String n;
  for (char c : fileName)
    if (isalnum((unsigned char)c)) n += (char)tolower((unsigned char)c);
  bool namesBoard = false;
  for (const char* b : kBoards) namesBoard |= n.indexOf(b) >= 0;
  if (!namesBoard) return "";
  bool ok = false;
  for (auto& m : s_match) ok |= n.indexOf(m) >= 0;
  for (auto& r : s_reject) ok &= n.indexOf(r) < 0;
  if (ok) return "";
  return "The file name suggests it's for a different board than this " + s_name +
         ". Firmware for another board can drive the wrong pins; use the " + s_name + " build.";
}

}  // namespace board
