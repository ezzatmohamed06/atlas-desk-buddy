// BOOT button (GPIO0) -> debounced gesture events
#pragma once
#include <Arduino.h>

enum class InputEvent : uint8_t {
  TAP,          // short press (after the double-tap window expired)
  DOUBLE_TAP,   // two short presses
  HOLD_START,   // held longer than HOLD_MS  -> push-to-talk begins
  HOLD_END,     // released after HOLD_START -> push-to-talk ends
};

void inputBegin();
bool inputGet(InputEvent& ev, TickType_t wait = 0);
bool inputPressed();          // raw debounced level
const char* inputEventName(InputEvent e);
