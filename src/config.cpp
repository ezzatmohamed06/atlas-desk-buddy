#include "config.h"
#include <Arduino.h>
#include <Preferences.h>

static Settings g_settings{VOLUME_DEFAULT, 0};
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

// NVS writes are deferred to avoid flash wear when the user taps volume repeatedly.
static void persist(const char* key, int value) {
  Preferences p;
  if (p.begin("atlas", false)) {
    p.putInt(key, value);
    p.end();
  }
}

void settingsLoad() {
  Preferences p;
  if (p.begin("atlas", true)) {
    g_settings.volume  = (uint8_t)constrain(p.getInt("vol", VOLUME_DEFAULT), 0, 100);
    g_settings.station = (int8_t)p.getInt("st", 0);
    p.end();
  }
}

Settings settingsGet() {
  portENTER_CRITICAL(&g_mux);
  Settings s = g_settings;
  portEXIT_CRITICAL(&g_mux);
  return s;
}

void settingsSetVolume(uint8_t v) {
  if (v > 100) v = 100;
  portENTER_CRITICAL(&g_mux);
  bool changed = g_settings.volume != v;
  g_settings.volume = v;
  portEXIT_CRITICAL(&g_mux);
  if (changed) persist("vol", v);
}

void settingsSetStation(int8_t s) {
  portENTER_CRITICAL(&g_mux);
  bool changed = g_settings.station != s;
  g_settings.station = s;
  portEXIT_CRITICAL(&g_mux);
  if (changed) persist("st", s);
}
