// Global operating state (drives the OLED and the controller logic)
#pragma once
#include <stdint.h>

// RADIO_DUCKED from the original plan is intentionally not used: with half-duplex audio the
// radio must be fully paused (not just quieter) while the mic listens, so assistant states
// (LISTENING / PROCESSING / SPEAKING) are shown instead and radio has its own "paused" flag.
enum class AppState : uint8_t {
  BOOT, IDLE, LISTENING, PROCESSING, SPEAKING, RADIO_PLAYING, ERROR
};

const char* appStateName(AppState s);
AppState appStateGet();
void appStateSet(AppState s);              // thread-safe; logs transition + heap

// Show an error for a while, then fall back to IDLE / RADIO_PLAYING.
// `msg` must be a string literal (stored by pointer).
void appShowError(const char* msg, uint32_t ms = 2500);
const char* appErrorText();

// Recompute the resting state (IDLE or RADIO_PLAYING) unless the assistant is busy.
void appRefreshRestingState();
void appTick();                            // call from loop(): expires error display
