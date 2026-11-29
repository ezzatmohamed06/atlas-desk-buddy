// Wi-Fi station with automatic reconnect + NTP time (needed for TLS)
#pragma once
#include <Arduino.h>
#include <WiFi.h>

// Reduced TX power against brown-outs on the breadboard supply. Raise towards
// WIFI_POWER_19_5dBm only after the power supply has been improved.
constexpr wifi_power_t WIFI_TX_POWER = WIFI_POWER_8_5dBm;

void wifiBegin();
bool wifiConnected();
int  wifiRssi();
bool wifiTimeSynced();
