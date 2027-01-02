#include "ui.h"

#include <U8g2lib.h>
#include <Wire.h>

#include "board.h"
#include "config.h"

namespace ui {

static U8G2* s_oled = nullptr;  // null: no display (headless)
static constexpr int COLS = 21;  // 6x10 font on 128 px

#ifdef MESHBOOT_EMU  // emulator builds: QEMU's GPIO0 reads as pressed
#define digitalRead(pin) HIGH
#endif

// The boot button always works too, so a board whose own button is somewhere
// else (or whose descriptor has the wrong pin) can never be stuck in the menu.
static constexpr int BOOT_PIN = 0;
static bool pressed() {
  return digitalRead(board::buttonPin()) == LOW || digitalRead(BOOT_PIN) == LOW;
}

static bool s_down = false;
static bool s_longFired = false;
static uint32_t s_downAt = 0;
static uint32_t s_lastChange = 0;

bool headless() { return s_oled == nullptr; }

void begin() {
  pinMode(BOOT_PIN, INPUT_PULLUP);
  pinMode(board::buttonPin(), INPUT_PULLUP);
  // If the button is already held at start-up, don't treat it as a press.
  s_down = pressed();
  s_longFired = s_down;

  const board::Display& d = board::display();
  if (d.type != "ssd1306" && d.type != "sh1106") return;
  // Only use the display if something answers at its address. A display
  // with a reset pin stays silent until it has been released from reset.
  if (d.rst >= 0) {
    pinMode(d.rst, OUTPUT);
    digitalWrite(d.rst, LOW);
    delay(10);
    digitalWrite(d.rst, HIGH);
    delay(10);
  }
  Wire.begin(d.sda, d.scl);
  // A display on a switched supply (the Heltecs) can need a moment after its
  // power comes on, so one unanswered call doesn't mean there isn't one.
  bool present = false;
  for (uint32_t start = millis(); !present;) {
    Wire.beginTransmission(d.addr);
    present = Wire.endTransmission() == 0;
    if (present || millis() - start >= DISPLAY_WAIT_MS) break;
    delay(20);
  }
  Wire.end();
  if (!present) {
    log_w("headless: no display answers on I2C");
    return;
  }
  uint8_t rst = d.rst < 0 ? U8X8_PIN_NONE : d.rst;
  if (d.type == "sh1106")
    s_oled = new U8G2_SH1106_128X64_NONAME_F_HW_I2C(U8G2_R0, rst, d.scl, d.sda);
  else
    s_oled = new U8G2_SSD1306_128X64_NONAME_F_HW_I2C(U8G2_R0, rst, d.scl, d.sda);
  s_oled->setI2CAddress(d.addr * 2);  // U8g2 takes the 8-bit form
  s_oled->begin();
  s_oled->setFont(u8g2_font_6x10_tr);
  s_oled->setFontPosTop();
}

Btn poll() {
  bool down = pressed();
  uint32_t now = millis();
  if (down != s_down && now - s_lastChange > 30) {  // debounce
    s_lastChange = now;
    s_down = down;
    if (down) {
      s_downAt = now;
      s_longFired = false;
    } else if (!s_longFired) {
      return Btn::Short;
    }
  }
  if (s_down && !s_longFired && now - s_downAt >= LONG_PRESS_MS) {
    s_longFired = true;
    return Btn::Long;
  }
  return Btn::None;
}

Btn waitButton(uint32_t timeoutMs) {
  for (uint32_t start = millis();;) {
    Btn b = poll();
    if (b != Btn::None) return b;
    if (timeoutMs && !s_down && millis() - start >= timeoutMs) return Btn::None;
    delay(10);
  }
}

void waitRelease() {
  while (pressed()) delay(10);
  s_down = false;
  s_longFired = false;
}

static String clip(const String& s, int n) {
  if ((int)s.length() <= n) return s;
  return s.substring(0, n - 1) + "~";
}

static void header(const String& title, const String& corner = "") {
  s_oled->drawStr(0, 0, clip(title, COLS - (int)corner.length() - 1).c_str());
  if (corner.length()) s_oled->drawStr(128 - 6 * corner.length(), 0, corner.c_str());
  s_oled->drawHLine(0, 11, 128);
}

void menu(const String& title, const String& corner, const std::vector<MenuItem>& items, int sel) {
  if (!s_oled) return;
  s_oled->clearBuffer();
  header(title, corner);
  const int rows = 4;
  int first = max(0, min(sel - 1, (int)items.size() - rows));
  for (int r = 0; r < rows && first + r < (int)items.size(); r++) {
    int i = first + r;
    int y = 14 + r * 10;
    String label = items[i].label;
    if (items[i].badge) label = String(items[i].badge) + " " + label;
    else label = "  " + label;
    if (i == sel) {
      s_oled->drawBox(0, y - 1, 128, 10);
      s_oled->setDrawColor(0);
      s_oled->drawStr(0, y, clip(label, COLS).c_str());
      s_oled->setDrawColor(1);
    } else {
      s_oled->drawStr(0, y, clip(label, COLS).c_str());
    }
  }
  s_oled->drawHLine(0, 54, 128);
  String detail = (sel >= 0 && sel < (int)items.size()) ? items[sel].detail : "";
  s_oled->drawStr(0, 55, clip(detail, COLS).c_str());
  s_oled->sendBuffer();
}

void message(const String& title, const String& l1, const String& l2, const String& l3,
             const String& l4) {
  if (!s_oled) {
    log_w("%s: %s %s %s %s", title.c_str(), l1.c_str(), l2.c_str(), l3.c_str(), l4.c_str());
    return;
  }
  s_oled->clearBuffer();
  header(title);
  const String* lines[] = {&l1, &l2, &l3, &l4};
  for (int i = 0; i < 4; i++) s_oled->drawStr(0, 14 + i * 12, clip(*lines[i], COLS).c_str());
  s_oled->sendBuffer();
}

void progress(const String& title, const String& label, int pct) {
  if (!s_oled) return;
  static uint32_t last = 0;
  static int lastPct = -1;
  // Redrawing costs ~25 ms over I2C; don't let it slow down flash work.
  if (pct == lastPct || (millis() - last < 150 && pct != 100 && pct != 0)) return;
  last = millis();
  lastPct = pct;
  pct = constrain(pct, 0, 100);
  s_oled->clearBuffer();
  header(title);
  s_oled->drawStr(0, 18, clip(label, COLS).c_str());
  s_oled->drawFrame(0, 34, 128, 12);
  s_oled->drawBox(2, 36, 124 * pct / 100, 8);
  s_oled->drawStr(0, 52, (String(pct) + "%").c_str());
  s_oled->sendBuffer();
}

bool confirm(const String& title, const String& question, const String& detail) {
  if (!s_oled) return false;  // can't ask: the answer is always the safe "no"
  waitRelease();
  s_oled->clearBuffer();
  header(title);
  s_oled->drawStr(0, 14, clip(question, COLS).c_str());
  s_oled->drawStr(0, 26, clip(detail, COLS).c_str());
  s_oled->drawHLine(0, 44, 128);
  s_oled->drawStr(0, 46, "Hold: yes");
  s_oled->drawStr(0, 55, "Press: no");
  s_oled->sendBuffer();
  Btn b = waitButton();
  waitRelease();
  return b == Btn::Long;
}

static std::vector<String> wrap(const String& text) {
  std::vector<String> out;
  String line, word;
  auto flushWord = [&]() {
    while (word.length() > COLS) {  // hard-break very long words
      if (line.length()) {
        out.push_back(line);
        line = "";
      }
      out.push_back(word.substring(0, COLS));
      word = word.substring(COLS);
    }
    if (!word.length()) return;
    if (line.length() + 1 + word.length() > COLS) {
      out.push_back(line);
      line = word;
    } else {
      line = line.length() ? line + " " + word : word;
    }
    word = "";
  };
  for (size_t i = 0; i <= text.length(); i++) {
    char c = i < text.length() ? text[i] : ' ';
    if (c == '\n') {
      flushWord();
      out.push_back(line);
      line = "";
    } else if (c == ' ') {
      flushWord();
    } else {
      word += c;
    }
  }
  if (line.length()) out.push_back(line);
  return out;
}

void longText(const String& title, const String& text, uint32_t timeoutMs) {
  if (!s_oled) {
    log_w("%s: %s", title.c_str(), text.c_str());
    return;
  }
  std::vector<String> lines = wrap(text);
  const int per = 4;
  int pages = max<int>(1, (lines.size() + per - 1) / per);
  waitRelease();
  for (int page = 0;;) {
    s_oled->clearBuffer();
    header(title, pages > 1 ? String(page + 1) + "/" + String(pages) : "");
    for (int i = 0; i < per && page * per + i < (int)lines.size(); i++)
      s_oled->drawStr(0, 13 + i * 10, lines[page * per + i].c_str());
    s_oled->drawHLine(0, 54, 128);
    s_oled->drawStr(0, 55, pages > 1 ? "Press:more  Hold:done" : "Hold: done");
    s_oled->sendBuffer();
    Btn b = waitButton(timeoutMs);
    if (b != Btn::Short) break;  // held, or timed out
    page = (page + 1) % pages;
  }
  waitRelease();
}

}  // namespace ui
