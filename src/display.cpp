#include "display.h"
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <math.h>
#include <atomic>
#include "app_state.h"
#include "audio_out.h"
#include "config.h"
#include "input.h"
#include "mic_in.h"
#include "radio.h"
#include "ui_anim.h"
#include "wifi_mgr.h"

static U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE, PIN_SCL, PIN_SDA);
static Buddy buddy;
static std::atomic<bool> g_testReq{false};
static std::atomic<bool> g_enabled{true};
static std::atomic<bool> g_freeze{false};      // keep the panel lit but stop I2C traffic
static std::atomic<int> g_contrast{160};
static constexpr uint32_t FRAME_MS = 40;           // 25 fps; a full frame takes ~25 ms at 400 kHz

// level history for the radio visualiser
static constexpr int HIST = 32;
static uint8_t g_hist[HIST];
static int g_histPos = 0;

// If a reset hit mid-transfer, the OLED can hold SDA low forever. Clocking SCL up to 9 times
// lets it finish its byte and release the bus (standard I2C bus recovery).
static void i2cBusRecover() {
  pinMode(PIN_SDA, INPUT_PULLUP);
  pinMode(PIN_SCL, OUTPUT_OPEN_DRAIN);
  for (int i = 0; i < 9 && digitalRead(PIN_SDA) == LOW; i++) {
    digitalWrite(PIN_SCL, LOW);  delayMicroseconds(5);
    digitalWrite(PIN_SCL, HIGH); delayMicroseconds(5);
  }
  // STOP condition: SDA low -> high while SCL high
  pinMode(PIN_SDA, OUTPUT_OPEN_DRAIN);
  digitalWrite(PIN_SDA, LOW);  delayMicroseconds(5);
  digitalWrite(PIN_SCL, HIGH); delayMicroseconds(5);
  digitalWrite(PIN_SDA, HIGH); delayMicroseconds(5);
  pinMode(PIN_SDA, INPUT);
  pinMode(PIN_SCL, INPUT);
}

static bool oledProbe() {
  Wire.beginTransmission(OLED_ADDR);
  return Wire.endTransmission() == 0;
}

bool displayBegin() {
  bool found = false;
  for (int attempt = 0; attempt < 3 && !found; attempt++) {
    if (attempt) {
      Wire.end();
      i2cBusRecover();
      Serial.printf("[OLED] no answer, I2C bus recovery (attempt %d)\n", attempt + 1);
    }
    Wire.begin(PIN_SDA, PIN_SCL, 100000);   // probe slowly, then go fast
    found = oledProbe();
  }
  if (!found) return false;
  Wire.setClock(I2C_HZ);
  u8g2.setI2CAddress(OLED_ADDR << 1);
  u8g2.setBusClock(I2C_HZ);
  if (!u8g2.begin()) return false;
  u8g2.setContrast(160);
  return true;
}

static void centered(const char* s, int y) { u8g2.drawStr((128 - u8g2.getStrWidth(s)) / 2, y, s); }

// 0..32767 peak -> 0..1 on a -60..0 dB scale
static float levelNorm(uint16_t peak) {
  if (peak < 33) return 0;
  float db = 20.0f * log10f(peak / 32767.0f);
  float v = (db + 60.0f) / 60.0f;
  return v < 0 ? 0 : (v > 1 ? 1 : v);
}

static void bottomBar(float v) {
  int w = (int)(v * 120);
  u8g2.drawFrame(3, 58, 122, 6);
  if (w > 0) u8g2.drawBox(4, 59, w, 4);
}

static void wifiBadge() {
#ifdef ATLAS_NO_WIFI
  return;                       // USB-bridge build: Wi-Fi is off on purpose, don't alarm anyone
#endif
  if (wifiConnected()) return;
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(0, 63, "no wifi");
}

static void testPattern() {
  u8g2.clearBuffer();
  u8g2.drawFrame(0, 0, 128, 64);
  u8g2.setFont(u8g2_font_helvB18_tr);
  centered("Atlas", 30);
  u8g2.setFont(u8g2_font_6x10_tr);
  centered("SSD1306 @0x3C", 46);
  centered("test pattern", 58);
  u8g2.sendBuffer();
  delay(1500);
  for (int inv = 0; inv < 2; inv++) {           // dead / stuck pixel check
    u8g2.clearBuffer();
    for (int y = 0; y < 64; y += 8)
      for (int x = 0; x < 128; x += 8)
        if ((((x ^ y) >> 3) & 1) ^ inv) u8g2.drawBox(x, y, 8, 8);
    u8g2.sendBuffer();
    delay(1000);
  }
  u8g2.clearBuffer();                           // geometry: border on all 4 edges, 8x4 grid
  u8g2.drawFrame(0, 0, 128, 64);
  for (int x = 16; x < 128; x += 16) u8g2.drawVLine(x, 0, 64);
  for (int y = 16; y < 64; y += 16) u8g2.drawHLine(0, y, 128);
  u8g2.sendBuffer();
  delay(1200);
  uint32_t t0 = micros();
  for (int i = 0; i < 10; i++) u8g2.sendBuffer();
  Serial.printf("[OLED] test pattern done, full frame = %lu us\n", (unsigned long)((micros() - t0) / 10));
}

static void drawRadio(uint32_t now) {
  RadioStatus rs = radioStatus();
  const char* name = rs.index >= 0 ? radioName(rs.index) : "Radio";

  // station name, scrolls if too long
  u8g2.setFont(u8g2_font_7x13B_tr);
  int w = u8g2.getStrWidth(name);
  int x = 0;
  if (w > 128) {
    int span = w - 128 + 24;
    int t = (now / 40) % (span * 2);
    x = -(t < span ? t : span * 2 - t) + 12;
    if (x > 0) x = 0;
    if (x < 128 - w) x = 128 - w;
  }
  u8g2.drawStr(x, 11, name);

  // status line
  u8g2.setFont(u8g2_font_5x7_tr);
  char line[32];
  if (!wifiConnected())
    snprintf(line, sizeof line, "NO WIFI");
  else if (rs.phase == RadioPhase::PLAYING)
    snprintf(line, sizeof line, "%s %uk %lukHz", rs.paused ? "PAUSED" : "PLAY", rs.kbps,
             (unsigned long)(rs.rate / 1000));
  else if (rs.phase == RadioPhase::BUFFERING)
    snprintf(line, sizeof line, "BUFFERING %u%%", rs.bufPct);
  else
    snprintf(line, sizeof line, "%s", radioPhaseName(rs.phase));
  u8g2.drawStr(0, 21, line);
  snprintf(line, sizeof line, "%d/%d", rs.index + 1, radioCount());
  u8g2.drawStr(128 - u8g2.getStrWidth(line), 21, line);

  // visualiser: scrolling output-level history (cheap; no FFT on this CPU budget)
  g_hist[g_histPos] = (uint8_t)(levelNorm(audioOutLevel()) * 28);
  g_histPos = (g_histPos + 1) % HIST;
  for (int i = 0; i < HIST; i++) {
    uint8_t h = g_hist[(g_histPos + i) % HIST];
    if (h) u8g2.drawBox(i * 4, 53 - h, 3, h);
  }

  // volume
  int vol = settingsGet().volume;
  u8g2.drawStr(0, 63, "VOL");
  u8g2.drawFrame(18, 57, 82, 7);
  u8g2.drawBox(19, 58, vol * 80 / 100, 5);
  snprintf(line, sizeof line, "%d", vol);
  u8g2.drawStr(104, 63, line);
}

static void render(uint32_t now) {
  AppState st = appStateGet();
  u8g2.clearBuffer();
  switch (st) {
    case AppState::BOOT:
      u8g2.setFont(u8g2_font_helvB18_tr);
      centered("Atlas", 32);
      u8g2.setFont(u8g2_font_6x10_tr);
      centered(wifiConnected() ? "online" : "connecting...", 52);
      break;
    case AppState::RADIO_PLAYING:
      drawRadio(now);
      break;
    default:                                   // IDLE / LISTENING / PROCESSING / SPEAKING / ERROR
      buddy.update(now, st, micLevelDb());
      buddy.draw(u8g2, now);
      if (st == AppState::ERROR) {
        u8g2.setFont(u8g2_font_6x10_tr);
        centered(appErrorText(), 63);
      } else if (st == AppState::IDLE) {
        wifiBadge();
      }
      break;
  }
  u8g2.sendBuffer();
}

static void displayTask(void*) {
  TickType_t lastWake = xTaskGetTickCount();
  uint32_t frames = 0, t0 = millis(), worst = 0;
  bool off = false;
  for (;;) {
    // Measured 2026-11-28: a lit panel puts ~-10 dBFS of ~85 Hz refresh noise into the mic via
    // the shared breadboard supply/ground (panel off: -55 dBFS). Until the wiring is improved,
    // the panel is dark while the mic is recording.
    // Any OLED current change disturbs the mic for ~1 s, so go dark as soon as BOOT is pressed
    // (push-to-talk recording starts ~0.75 s later, after HOLD_MS + chirp + half-duplex tail).
    bool quiet = OLED_OFF_WHILE_LISTENING &&
                 (appStateGet() == AppState::LISTENING || inputPressed());
    static bool blanked = false;
    if (quiet && g_enabled.load()) {         // panel stays powered, all pixels dark, no traffic
      if (!blanked) { u8g2.clearBuffer(); u8g2.sendBuffer(); blanked = true; }
      vTaskDelay(pdMS_TO_TICKS(20));
      lastWake = xTaskGetTickCount();
      continue;
    }
    blanked = false;
    if (!g_enabled.load()) {                 // panel off, no I2C traffic
      if (!off) { u8g2.setPowerSave(1); off = true; }
      vTaskDelay(pdMS_TO_TICKS(100));
      lastWake = xTaskGetTickCount();
      continue;
    }
    if (off) { u8g2.setPowerSave(0); off = false; }
    static int appliedContrast = 160;
    if (g_contrast.load() != appliedContrast) {
      appliedContrast = g_contrast.load();
      u8g2.setContrast((uint8_t)appliedContrast);
    }
    if (g_freeze.load()) { vTaskDelay(pdMS_TO_TICKS(50)); lastWake = xTaskGetTickCount(); continue; }
    if (g_testReq.exchange(false)) { testPattern(); lastWake = xTaskGetTickCount(); }
    uint32_t s = micros();
    render(millis());
    uint32_t took = micros() - s;
    if (took > worst) worst = took;
    frames++;
    if (millis() - t0 >= 60000) {
      Serial.printf("[OLED] %.1f fps, worst frame %lu us, stack free %u B\n",
                    frames * 1000.0f / (millis() - t0), (unsigned long)worst,
                    (unsigned)uxTaskGetStackHighWaterMark(nullptr));
      frames = 0; worst = 0; t0 = millis();
    }
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(FRAME_MS));
  }
}

void displayStartTask() {
  randomSeed(esp_random());
  xTaskCreatePinnedToCore(displayTask, "display", 4096, nullptr, 1, nullptr, 1);
}

void displayPoke() { buddy.poke(); }

bool displaySetEmotion(const char* name, uint32_t ms) {
  Expr e;
  if (!exprFromName(name, e)) return false;
  buddy.setEmotion(e, ms);
  return true;
}

void displayListEmotions() {
  for (uint8_t i = 0; i < (uint8_t)Expr::COUNT; i++) Serial.printf(" %s", exprName((Expr)i));
  Serial.println();
}
void displayRunTestPattern() { g_testReq = true; }
void displaySetEnabled(bool on) { g_enabled = on; }
void displaySetFrozen(bool f) { g_freeze = f; }
void displaySetContrast(uint8_t c) { g_contrast = c; }
