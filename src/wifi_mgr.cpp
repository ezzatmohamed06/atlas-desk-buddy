#include "wifi_mgr.h"
#include <WiFi.h>
#include <time.h>
#include <atomic>
#include "config.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "include/secrets.h missing: copy include/secrets.h.example to include/secrets.h and fill it in"
#endif

static std::atomic<bool> g_up{false};

static void onEvent(arduino_event_id_t ev, arduino_event_info_t info) {
  switch (ev) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      g_up = true;
      Serial.printf("[WIFI] connected, IP %s, RSSI %d dBm, TX power setting %d\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(), (int)WiFi.getTxPower());
      configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      if (g_up) Serial.printf("[WIFI] disconnected (reason %d), auto-reconnecting\n",
                              info.wifi_sta_disconnected.reason);
      g_up = false;
      break;
    default:
      break;
  }
}

static void watchdogTask(void*) {
  // WiFi.setAutoReconnect covers most drops; this catches the rest.
  uint32_t downSince = 0;
  for (;;) {
    if (g_up) downSince = 0;
    else {
      if (!downSince) downSince = millis();
      if (millis() - downSince > 20000) {
        Serial.println("[WIFI] still down after 20 s, restarting connection");
        WiFi.disconnect();
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        downSince = millis();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void wifiBegin() {
#ifdef ATLAS_NO_WIFI
  Serial.println("[WIFI] disabled by ATLAS_NO_WIFI build flag");
  return;
#endif
  WiFi.onEvent(onEvent);
  WiFi.mode(WIFI_STA);
  // Brown-out mitigation: full TX power (~20 dBm) draws current spikes this breadboard supply
  // can't deliver (confirmed: reset loop with Wi-Fi on, stable with Wi-Fi off).
  WiFi.setTxPower(WIFI_TX_POWER);
  WiFi.setHostname("atlas");
  WiFi.setSleep(false);          // modem sleep causes stream dropouts; USB-powered anyway
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("[WIFI] connecting to \"%s\" ...\n", WIFI_SSID);
  xTaskCreatePinnedToCore(watchdogTask, "wifi_wd", 2560, nullptr, 1, nullptr, 0);
}

bool wifiConnected() { return g_up.load(); }
int  wifiRssi() { return g_up ? WiFi.RSSI() : 0; }
bool wifiTimeSynced() { return time(nullptr) > 1700000000; }
