// SSD1306 128x64 over I2C (U8g2). One task owns the bus and renders the current AppState.
#pragma once
#include <stdint.h>

bool displayBegin();          // false if the OLED does not answer
void displayStartTask();      // ~25 fps render task
void displayPoke();           // user feedback: hop + blink
// Show an expression for ms (e.g. from the AI). Names: see displayListEmotions(). false = unknown.
bool displaySetEmotion(const char* name, uint32_t ms);
void displayListEmotions();
void displayRunTestPattern(); // request the Phase 2 test pattern (runs in the display task)
void displaySetEnabled(bool on); // off = panel power-save + no I2C traffic
void displaySetFrozen(bool f);   // panel stays lit, no more I2C updates
void displaySetContrast(uint8_t c);
