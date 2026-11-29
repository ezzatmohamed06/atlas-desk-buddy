#include "app_state.h"
#include <Arduino.h>
#include <atomic>
#include "assistant.h"
#include "radio.h"

static std::atomic<AppState> g_state{AppState::BOOT};
static std::atomic<const char*> g_err{""};
static std::atomic<uint32_t> g_errUntil{0};

const char* appStateName(AppState s) {
  switch (s) {
    case AppState::BOOT:          return "BOOT";
    case AppState::IDLE:          return "IDLE";
    case AppState::LISTENING:     return "LISTENING";
    case AppState::PROCESSING:    return "PROCESSING";
    case AppState::SPEAKING:      return "SPEAKING";
    case AppState::RADIO_PLAYING: return "RADIO_PLAYING";
    case AppState::ERROR:         return "ERROR";
  }
  return "?";
}

AppState appStateGet() { return g_state.load(); }

void appStateSet(AppState s) {
  AppState old = g_state.exchange(s);
  if (old == s) return;
  Serial.printf("[STATE] %s -> %s | heap free %lu, min free %lu, largest %lu\n",
                appStateName(old), appStateName(s), (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMinFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
}

void appShowError(const char* msg, uint32_t ms) {
  Serial.printf("[ERROR] %s\n", msg);
  g_err = msg;
  g_errUntil = millis() + ms;
  appStateSet(AppState::ERROR);
}

const char* appErrorText() { return g_err.load(); }

void appRefreshRestingState() {
  if (assistantBusy()) return;
  if (g_state.load() == AppState::ERROR && (int32_t)(millis() - g_errUntil.load()) < 0) return;
  appStateSet(radioActive() ? AppState::RADIO_PLAYING : AppState::IDLE);
}

void appTick() {
  if (g_state.load() == AppState::ERROR && (int32_t)(millis() - g_errUntil.load()) >= 0) {
    if (assistantBusy()) return;  // assistant will set its own state
    appStateSet(radioActive() ? AppState::RADIO_PLAYING : AppState::IDLE);
  }
}
