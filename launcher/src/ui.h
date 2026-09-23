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
Btn waitButton();           // blocking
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
// Short press pages forward; hold to dismiss.
void longText(const String& title, const String& text);

}  // namespace ui
