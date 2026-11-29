#include "audio_out.h"
#include <math.h>
#include <atomic>
#include "driver/i2s_std.h"
#include "config.h"

static i2s_chan_handle_t g_tx = nullptr;
static SemaphoreHandle_t g_lock = nullptr;
static uint32_t g_rate = 0;
static int32_t g_gainQ15 = 0;                   // current (ramped) gain
static std::atomic<uint16_t> g_level{0};
static std::atomic<uint32_t> g_lastAudible{0};
static std::atomic<uint32_t> g_lastWrite{0};
// The TX clocks only run while something plays. Measured: with I2S0 clocking idle zeros the
// INMP441 picked up a steady ~85 Hz tone at about -10 dBFS (breadboard crosstalk / aliasing).
static bool g_enabled = false;                 // changed under lock only

static void ensureOn() {
  if (!g_enabled && i2s_channel_enable(g_tx) == ESP_OK) g_enabled = true;
}

static constexpr size_t BLOCK_FRAMES = 256;
static int16_t g_block[BLOCK_FRAMES * 2];      // stereo scratch, used under lock

bool audioOutBegin() {
  g_lock = xSemaphoreCreateRecursiveMutex();

  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = 6;
  cc.dma_frame_num = 240;
  cc.auto_clear = true;        // underrun -> zeros, never a repeating buzz
  if (i2s_new_channel(&cc, &g_tx, nullptr) != ESP_OK) return false;

  g_rate = 16000;
  i2s_std_config_t sc = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(g_rate),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)PIN_AMP_BCLK,
      .ws   = (gpio_num_t)PIN_AMP_LRC,
      .dout = (gpio_num_t)PIN_AMP_DIN,
      .din  = I2S_GPIO_UNUSED,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  return i2s_channel_init_std_mode(g_tx, &sc) == ESP_OK;   // enabled on first write
}

// 3 s, not shorter: switching the amp's clocks off disturbs the shared breadboard supply and
// showed up in the mic for ~1 s - it must not happen right after the push-to-talk chirp.
static constexpr uint32_t TX_IDLE_OFF_MS = 3000;

void audioOutIdleCheck() {
  if (!g_enabled || millis() - g_lastWrite.load() < TX_IDLE_OFF_MS) return;
  if (!audioOutLock(0)) return;
  if (g_enabled && millis() - g_lastWrite.load() >= TX_IDLE_OFF_MS) {
    i2s_channel_disable(g_tx);
    g_enabled = false;
  }
  audioOutUnlock();
}

bool audioOutLock(TickType_t wait) { return xSemaphoreTakeRecursive(g_lock, wait) == pdTRUE; }
void audioOutUnlock() { xSemaphoreGiveRecursive(g_lock); }

void audioOutSetRate(uint32_t hz) {
  if (!g_tx || hz == g_rate || hz < 8000 || hz > 48000) return;
  audioOutLock();
  bool was = g_enabled;
  if (was) i2s_channel_disable(g_tx);
  i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(hz);
  if (i2s_channel_reconfig_std_clock(g_tx, &clk) == ESP_OK) g_rate = hz;
  if (was) i2s_channel_enable(g_tx);
  audioOutUnlock();
  Serial.printf("[AUDIO] rate %lu Hz\n", (unsigned long)g_rate);
}

uint32_t audioOutRate() { return g_rate; }

static int32_t targetGainQ15() {
  float g = settingsGet().volume / 100.0f * VOLUME_CAP;
  return (int32_t)(g * 32767.0f);
}

static inline int16_t sat16(int32_t v) {
  return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t)v);
}

// apply ramped gain to an interleaved stereo block in place, track peak, write to DMA
static void emitBlock(int16_t* lr, size_t frames) {
  int32_t target = targetGainQ15();
  int32_t step = (target - g_gainQ15) / (int32_t)frames;
  int32_t peak = 0;
  for (size_t i = 0; i < frames; i++) {
    g_gainQ15 += step;
    int32_t l = ((int32_t)lr[2 * i] * g_gainQ15) >> 15;
    int32_t r = ((int32_t)lr[2 * i + 1] * g_gainQ15) >> 15;
    lr[2 * i] = sat16(l);
    lr[2 * i + 1] = sat16(r);
    int32_t a = abs(l) > abs(r) ? abs(l) : abs(r);
    if (a > peak) peak = a;
  }
  g_gainQ15 = target;
  if (peak > 64) g_lastAudible = millis();
  uint16_t old = g_level.load();
  g_level = (uint16_t)(peak > old ? (peak > 32767 ? 32767 : peak) : old - (old >> 3));

  ensureOn();
  size_t written = 0;
  i2s_channel_write(g_tx, lr, frames * 4, &written, portMAX_DELAY);
  g_lastWrite = millis();
}

void audioOutWriteMono(const int16_t* s, size_t n) {
  audioOutLock();
  while (n) {
    size_t f = n > BLOCK_FRAMES ? BLOCK_FRAMES : n;
    for (size_t i = 0; i < f; i++) g_block[2 * i] = g_block[2 * i + 1] = s[i];
    emitBlock(g_block, f);
    s += f; n -= f;
  }
  audioOutUnlock();
}

void audioOutWriteStereo(const int16_t* lr, size_t frames) {
  audioOutLock();
  while (frames) {
    size_t f = frames > BLOCK_FRAMES ? BLOCK_FRAMES : frames;
    memcpy(g_block, lr, f * 4);
    emitBlock(g_block, f);
    lr += 2 * f; frames -= f;
  }
  audioOutUnlock();
}

void audioOutSilence(uint32_t ms) {
  audioOutLock();
  size_t frames = (size_t)((uint64_t)g_rate * ms / 1000);
  memset(g_block, 0, sizeof g_block);
  ensureOn();
  g_lastWrite = millis();
  while (frames) {
    size_t f = frames > BLOCK_FRAMES ? BLOCK_FRAMES : frames;
    size_t w;
    i2s_channel_write(g_tx, g_block, f * 4, &w, portMAX_DELAY);
    frames -= f;
  }
  audioOutUnlock();
}

static void synth(float f0, float f1, uint32_t ms, float amp) {
  audioOutLock();
  audioOutSetRate(16000);
  const float rate = 16000.0f;
  size_t total = (size_t)(rate * ms / 1000.0f);
  size_t fade = (size_t)(rate * 0.005f);          // 5 ms fades: no clicks
  float phase = 0;
  int16_t buf[BLOCK_FRAMES];
  for (size_t i = 0; i < total;) {
    size_t f = total - i > BLOCK_FRAMES ? BLOCK_FRAMES : total - i;
    for (size_t k = 0; k < f; k++, i++) {
      float t = (float)i / total;
      float hz = f0 * powf(f1 / f0, t);           // exponential sweep (f0 == f1 -> tone)
      phase += 2.0f * (float)M_PI * hz / rate;
      if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      float env = 1.0f;
      if (i < fade) env = (float)i / fade;
      else if (total - i < fade) env = (float)(total - i) / fade;
      buf[k] = (int16_t)(sinf(phase) * amp * env * 32767.0f);
    }
    audioOutWriteMono(buf, f);
  }
  audioOutSilence(20);
  audioOutUnlock();
}

void audioOutTone(float hz, uint32_t ms, float amp) { synth(hz, hz, ms, amp); }
void audioOutSweep(float f0, float f1, uint32_t ms, float amp) { synth(f0, f1, ms, amp); }

uint16_t audioOutLevel() {
  // decay when nothing is written
  uint16_t v = g_level.load();
  if (v && millis() - g_lastAudible.load() > 100) {
    v = v - (v >> 2) - 1;            // never underflows: v >= 1 here
    g_level = v;
  }
  return v;
}

uint32_t audioOutIdleMs() { return millis() - g_lastAudible.load(); }
