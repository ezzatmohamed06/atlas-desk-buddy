// Atlas – hardware map, tuning constants and persisted settings
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---------------- pins (HANDOFF.md section 2 – do not change without rewiring) -------------
constexpr int      PIN_SDA   = 21;
constexpr int      PIN_SCL   = 22;
constexpr uint8_t  OLED_ADDR = 0x3C;      // confirmed by I2C scan
constexpr uint32_t I2C_HZ    = 400000;

constexpr int PIN_AMP_LRC  = 25;          // I2S0 -> MAX98357A
constexpr int PIN_AMP_BCLK = 26;
constexpr int PIN_AMP_DIN  = 27;

constexpr int PIN_MIC_BCLK = 32;          // I2S1 <- INMP441, data on LEFT slot (confirmed)
constexpr int PIN_MIC_WS   = 33;
constexpr int PIN_MIC_SD   = 13;

constexpr int PIN_BOOT = 0;               // push-to-talk, active low

// ---------------- audio ----------------
// Speaker rating unknown + only 200 uF bulk capacitance -> hard cap on output gain.
// Raise ONLY after the speaker rating is known and a brown-out test passed.
constexpr float    VOLUME_CAP       = 0.50f;
constexpr uint8_t  VOLUME_DEFAULT   = 60;     // user volume 0..100 (scaled by VOLUME_CAP)
constexpr uint8_t  VOLUME_STEP      = 10;

constexpr uint32_t MIC_RATE         = 16000;
constexpr int      MIC_GAIN_SHIFT   = 6;      // 24-bit sample >> 6 -> int16 with +12 dB gain
constexpr uint32_t MIC_TAIL_MS      = 250;    // half-duplex: mic ignored this long after speaker output
constexpr float    MIC_HPF_HZ       = 300.0f; // 4th-order high-pass: kills DC + OLED hum (85 Hz)

// OLED refresh current couples into the mic on the breadboard (-10 dBFS hum, mostly 85 Hz).
// The 300 Hz high-pass (MIC_HPF_HZ) brings it down to about -36 dBFS, so the character can stay
// animated while listening. Set true to blank the panel while recording (cleanest audio).
constexpr bool     OLED_OFF_WHILE_LISTENING = false;

// ---------------- input ----------------
constexpr uint32_t HOLD_MS          = 350;    // press longer than this = push-to-talk
constexpr uint32_t DOUBLE_TAP_MS    = 350;

// ---------------- assistant ----------------
constexpr uint32_t MAX_RECORD_MS    = 15000;
constexpr uint32_t MIN_RECORD_MS    = 400;    // shorter captures are discarded
constexpr uint32_t SESSION_IDLE_MS  = 5UL * 60 * 1000;  // new conversation after 5 min idle
constexpr uint32_t BACKEND_TIMEOUT_MS = 30000;

// ---------------- radio ----------------
constexpr size_t   RADIO_BUF_BYTES  = 24 * 1024;   // ~1.5 s at 128 kbit/s (no PSRAM!)
constexpr size_t   RADIO_PREBUF     = 12 * 1024;

// ---------------- time ----------------
// POSIX TZ string. ASSUMPTION: Germany (CET/CEST). Change if you are elsewhere.
constexpr const char* TZ_INFO = "CET-1CEST,M3.5.0,M10.5.0/3";

// ---------------- persisted settings (NVS) ----------------
struct Settings {
  uint8_t volume;        // 0..100
  int8_t  station;       // last station index
};
void     settingsLoad();
Settings settingsGet();
void     settingsSetVolume(uint8_t v);
void     settingsSetStation(int8_t s);
