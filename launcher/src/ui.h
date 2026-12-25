#pragma once
// One button (PRG on Heltec, BOOT on T-Beam) drives everything:
//   short press  = next item / "no"
//   hold (0.7 s) = select / "yes"

#include <Arduino.h>
#include <vector>

namespace ui {

enum class Btn { None, Short, Long };

void begin();              // after board::begin()
bool headless();            // no display: no menu, messages go to the log
Btn poll();                 // non-blocking
Btn waitButton(uint32_t timeoutMs = 0);  // blocking; None if it timed out
void waitRelease();

struct MenuItem {
  String label;
  String detail;            // second, smaller line when selected
  char badge = 0;           // e.g. '*' = default, '!' = blocked
};

void menu(const String& title, const String& corner, const std::vector<MenuItem>& items, int sel);
void message(const String& title, const String& l1, const String& l2 = "", const String& l3 = "",
             const String& l4 = "");
void progress(const String& title, const String& label, int pct);
bool confirm(const String& title, const String& question, const String& detail = "");

// Show a long message word-wrapped over as many pages as needed.
// Short press pages forward; hold to dismiss. With a timeout it also goes away
// by itself once no button has been pressed for that long, so a notice can't
// keep an unattended board from starting.
void longText(const String& title, const String& text, uint32_t timeoutMs = 0);

}  // namespace ui
