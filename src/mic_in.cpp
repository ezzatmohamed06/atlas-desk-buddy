#include "mic_in.h"
#include <math.h>
#include <atomic>
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "freertos/stream_buffer.h"
#include "audio_out.h"
#include "config.h"

static i2s_chan_handle_t g_rx = nullptr;
static StreamBufferHandle_t g_sb = nullptr;      // int16 mono capture, 0.5 s
static std::atomic<bool> g_capture{false};
static std::atomic<float> g_db{-120.0f};
static std::atomic<uint16_t> g_peak{0};

static constexpr size_t FRAMES = 256;            // 16 ms per read
static int32_t g_raw[FRAMES * 2];                // stereo 32-bit slots
static int16_t g_pcm[FRAMES];

static void micTask(void*);

bool micBegin() {
  g_sb = xStreamBufferCreate(16000, 2);
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  cc.dma_desc_num = 4;
  cc.dma_frame_num = FRAMES;
  if (i2s_new_channel(&cc, nullptr, &g_rx) != ESP_OK) return false;

  // Stereo read on purpose: proven on this board (diagnostics showed the mic on the left
  // slot, right slot empty). Avoids the ESP32 mono-slot selection quirks. 64 BCLK/frame.
  i2s_std_config_t sc = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(MIC_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)PIN_MIC_BCLK,
      .ws   = (gpio_num_t)PIN_MIC_WS,
      .dout = I2S_GPIO_UNUSED,
      .din  = (gpio_num_t)PIN_MIC_SD,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  if (i2s_channel_init_std_mode(g_rx, &sc) != ESP_OK) return false;
  gpio_pulldown_en((gpio_num_t)PIN_MIC_SD);
  if (i2s_channel_enable(g_rx) != ESP_OK) return false;
  xTaskCreatePinnedToCore(micTask, "mic", 3072, nullptr, 5, nullptr, 1);
  return true;
}

// 4th-order Butterworth high-pass (two biquads, RBJ cookbook, transposed direct form II).
// Removes the mic's DC and the OLED's refresh hum (measured: 85 Hz + 25/50/75 Hz) while
// keeping the speech band (300-3400 Hz).
struct Biquad {
  float b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
  void highpass(float f0, float fs, float q) {
    float w = 2.0f * (float)M_PI * f0 / fs, c = cosf(w), al = sinf(w) / (2.0f * q), a0 = 1.0f + al;
    b0 = (1.0f + c) / 2.0f / a0; b1 = -(1.0f + c) / a0; b2 = b0;
    a1 = -2.0f * c / a0; a2 = (1.0f - al) / a0;
  }
  inline float run(float x) {
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

static void micTask(void*) {
  Biquad hp1, hp2;
  hp1.highpass(MIC_HPF_HZ, MIC_RATE, 0.5412f);    // Q pair of a 4th-order Butterworth
  hp2.highpass(MIC_HPF_HZ, MIC_RATE, 1.3066f);
  // pre-load the first stage with the mic's DC so the filter does not ring at start-up
  for (;;) {
    size_t got = 0;
    if (i2s_channel_read(g_rx, g_raw, sizeof g_raw, &got, pdMS_TO_TICKS(100)) != ESP_OK) continue;
    size_t n = got / 8;
    double sq = 0;
    int32_t pk = 0;
    for (size_t i = 0; i < n; i++) {
      float x = (float)(g_raw[2 * i] >> 8);       // left slot, 24-bit MSB-aligned
      float y = hp2.run(hp1.run(x));
      // y is on a 24-bit scale: y / 2^8 = unity int16, y / 2^MIC_GAIN_SHIFT adds gain
      int32_t v = (int32_t)(y / (float)(1 << MIC_GAIN_SHIFT));
      if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
      g_pcm[i] = (int16_t)v;
      sq += (double)v * v;
      if (abs(v) > pk) pk = abs(v);
    }
    if (n) {
      double rms = sqrt(sq / n);
      g_db = rms > 0 ? (float)(20.0 * log10(rms / 32768.0)) : -120.0f;
      g_peak = (uint16_t)pk;
    }
    // half-duplex gate
    if (g_capture.load() && audioOutIdleMs() >= MIC_TAIL_MS)
      xStreamBufferSend(g_sb, g_pcm, n * 2, 0);   // drop if the consumer is too slow
  }
}

void micCaptureBegin() {
  g_capture = false;
  while (xStreamBufferReset(g_sb) != pdPASS) vTaskDelay(1);
  g_capture = true;
}

void micCaptureEnd() { g_capture = false; }

size_t micCaptureRead(int16_t* dst, size_t maxSamples, TickType_t wait) {
  return xStreamBufferReceive(g_sb, dst, maxSamples * 2, wait) / 2;
}

float micLevelDb() { return g_db.load(); }
uint16_t micPeak() { return g_peak.load(); }
