#include "radio.h"
#include <atomic>
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HTTPClient.h>
#include "freertos/stream_buffer.h"
#include "MP3DecoderHelix.h"
#include "AACDecoderHelix.h"
#include "audio_out.h"
#include "app_state.h"
#include "config.h"
#include "wifi_mgr.h"

#if __has_include("stations.h")
#include "stations.h"
#else
#error "include/stations.h missing: copy include/stations.h.example to include/stations.h"
#endif

static constexpr int N_STATIONS = sizeof(ATLAS_STATIONS) / sizeof(ATLAS_STATIONS[0]);

enum class Codec : uint8_t { MP3, AAC };
struct Cmd { int index; };          // -1 = stop

static QueueHandle_t g_cmd;
static StreamBufferHandle_t g_sb;
static std::atomic<RadioPhase> g_phase{RadioPhase::STOPPED};
static std::atomic<bool> g_paused{false};
static std::atomic<int> g_index{-1};
static std::atomic<uint32_t> g_gen{0};     // bumps on every new connection / stop
static std::atomic<Codec> g_codec{Codec::MP3};
static std::atomic<uint16_t> g_kbps{0};
static std::atomic<uint32_t> g_rate{0};

// ------------------------------------------------------------------ helpers
const char* radioPhaseName(RadioPhase p) {
  switch (p) {
    case RadioPhase::STOPPED:    return "stopped";
    case RadioPhase::CONNECTING: return "connecting";
    case RadioPhase::BUFFERING:  return "buffering";
    case RadioPhase::PLAYING:    return "playing";
    case RadioPhase::RETRYING:   return "retrying";
  }
  return "?";
}

int radioCount() { return N_STATIONS; }
const char* radioName(int i) { return (i >= 0 && i < N_STATIONS) ? ATLAS_STATIONS[i].name : ""; }

int radioFind(const char* name) {
  if (!name || !*name) return -1;
  String q(name); q.toLowerCase(); q.trim();
  for (int i = 0; i < N_STATIONS; i++) {
    String s(ATLAS_STATIONS[i].name); s.toLowerCase();
    if (s == q) return i;
  }
  for (int i = 0; i < N_STATIONS; i++) {
    String s(ATLAS_STATIONS[i].name); s.toLowerCase();
    if (s.indexOf(q) >= 0 || q.indexOf(s) >= 0) return i;
  }
  return -1;
}

static void setPhase(RadioPhase p) {
  RadioPhase old = g_phase.exchange(p);
  if (old != p) {
    Serial.printf("[RADIO] %s\n", radioPhaseName(p));
    if (old == RadioPhase::STOPPED || p == RadioPhase::STOPPED) appRefreshRestingState();
  }
}

static void resetBuffer() {
  while (xStreamBufferReset(g_sb) != pdPASS) vTaskDelay(2);   // fails while a reader blocks
}

// ------------------------------------------------------------------ decoder side (core 1)
static void onPcm(int rate, int chans, short* pcm, size_t samples, uint32_t gen) {
  if (gen != g_gen.load() || g_paused.load()) return;
  if (!audioOutLock(pdMS_TO_TICKS(200))) return;
  audioOutSetRate((uint32_t)rate);
  g_rate = rate;
  if (chans == 2) audioOutWriteStereo(pcm, samples / 2);
  else            audioOutWriteMono(pcm, samples);
  audioOutUnlock();
}

static uint32_t g_decGen = 0;   // generation the decoder instance belongs to (decoder task only)

static void mp3Cb(MP3FrameInfo& info, short* pcm, size_t len, void*) {
  g_kbps = info.bitrate / 1000;
  onPcm(info.samprate, info.nChans, pcm, len, g_decGen);
}
static void aacCb(_AACFrameInfo& info, short* pcm, size_t len, void*) {
  g_kbps = info.bitRate / 1000;
  onPcm(info.sampRateOut, info.nChans, pcm, len, g_decGen);
}

// CommonHelix has no virtual destructor -> always delete through the concrete type.
static libhelix::MP3DecoderHelix* g_mp3 = nullptr;
static libhelix::AACDecoderHelix* g_aac = nullptr;

static void freeDecoder() {
  delete g_mp3; g_mp3 = nullptr;
  delete g_aac; g_aac = nullptr;
}

static void decoderTask(void*) {
  static uint8_t buf[1024];
  bool buffering = true;
  int empty = 0;

  for (;;) {
    RadioPhase ph = g_phase.load();
    bool streaming = ph == RadioPhase::BUFFERING || ph == RadioPhase::PLAYING;
    if (!streaming || g_paused.load()) {
      if (!streaming) freeDecoder();       // give the ~30 KB back while stopped
      buffering = true;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    uint32_t gen = g_gen.load();
    if ((!g_mp3 && !g_aac) || gen != g_decGen) {
      freeDecoder();
      g_decGen = gen;
      bool ok;
      if (g_codec.load() == Codec::AAC) { g_aac = new libhelix::AACDecoderHelix(aacCb); ok = g_aac->begin(); }
      else                              { g_mp3 = new libhelix::MP3DecoderHelix(mp3Cb); ok = g_mp3->begin(); }
      if (!ok) {
        Serial.printf("[RADIO] decoder alloc failed (heap %lu)\n", (unsigned long)ESP.getFreeHeap());
        freeDecoder();
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;
      }
      Serial.printf("[RADIO] decoder ready, heap %lu, largest block %lu\n",
                    (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
      buffering = true;
    }

    size_t avail = xStreamBufferBytesAvailable(g_sb);
    if (buffering) {
      if (avail < RADIO_PREBUF) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
      buffering = false;
      setPhase(RadioPhase::PLAYING);
    }

    size_t n = xStreamBufferReceive(g_sb, buf, sizeof buf, pdMS_TO_TICKS(50));
    if (n == 0) {
      if (++empty > 10) {                         // ~0.5 s starved -> re-buffer
        empty = 0; buffering = true;
        if (g_phase.load() == RadioPhase::PLAYING) setPhase(RadioPhase::BUFFERING);
      }
      continue;
    }
    empty = 0;
    if (g_mp3) g_mp3->write(buf, n);
    else if (g_aac) g_aac->write(buf, n);
  }
}

// ------------------------------------------------------------------ network side (core 0)
static bool cmdPending() { Cmd c; return xQueuePeek(g_cmd, &c, 0) == pdTRUE; }

// Streams one station until a command arrives (returns true) or the stream fails (false).
static bool streamStation(int idx) {
  static NetworkClient plain;
  static NetworkClientSecure secure;
  HTTPClient http;
  String url = ATLAS_STATIONS[idx].url;
  const char* hdrs[] = {"Content-Type", "Location", "icy-br"};
  int code = 0;

  setPhase(RadioPhase::CONNECTING);
  for (int hop = 0; hop < 4; hop++) {          // manual redirects (may switch http <-> https)
    bool tls = url.startsWith("https://");
    if (tls) secure.setInsecure();   // public streams, no secrets sent; see HANDOFF.md
    http.setReuse(false);
    http.setConnectTimeout(5000);
    http.setTimeout(8000);
    http.setUserAgent("Atlas/0.1 (ESP32)");
    if (!http.begin(tls ? (NetworkClient&)secure : plain, url)) return false;
    http.collectHeaders(hdrs, 3);
    code = http.GET();
    if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
      url = http.header("Location");
      http.end();
      Serial.printf("[RADIO] redirect -> %s\n", url.c_str());
      continue;
    }
    break;
  }
  if (code != 200) {
    Serial.printf("[RADIO] HTTP %d for %s (heap %lu)\n", code, ATLAS_STATIONS[idx].name,
                  (unsigned long)ESP.getFreeHeap());
    http.end();
    return false;
  }

  String ct = http.header("Content-Type");
  ct.toLowerCase();
  Codec codec = (ct.indexOf("aac") >= 0 || ct.indexOf("mp4") >= 0) ? Codec::AAC : Codec::MP3;
  if (ct.indexOf("mpegurl") >= 0 || ct.indexOf("scpls") >= 0) {
    Serial.println("[RADIO] URL is a playlist / HLS, not a direct stream - unsupported");
    http.end();
    return false;
  }
  Serial.printf("[RADIO] %s: %s, %s\n", ATLAS_STATIONS[idx].name, ct.c_str(),
                codec == Codec::AAC ? "AAC" : "MP3");

  // new generation: decoder re-inits, stale PCM is dropped
  resetBuffer();
  g_codec = codec;
  g_gen++;
  setPhase(RadioPhase::BUFFERING);

  NetworkClient* s = http.getStreamPtr();
  static uint8_t buf[2048];
  uint32_t lastData = millis();
  bool result = false;
  while (true) {
    if (cmdPending()) { result = true; break; }
    if (!wifiConnected()) break;
    int avail = s->available();
    if (avail > 0) {
      int n = s->read(buf, avail > (int)sizeof buf ? sizeof buf : avail);
      if (n <= 0) continue;
      lastData = millis();
      if (g_paused.load()) {
        // keep the connection alive; drop data once the buffer is full
        if (xStreamBufferSpacesAvailable(g_sb) >= (size_t)n) xStreamBufferSend(g_sb, buf, n, 0);
      } else {
        size_t off = 0;
        while (off < (size_t)n && !cmdPending())
          off += xStreamBufferSend(g_sb, buf + off, n - off, pdMS_TO_TICKS(100));
      }
    } else {
      if (!s->connected() || millis() - lastData > 10000) {
        Serial.println("[RADIO] stream ended / stalled");
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  http.end();
  return result;
}

static void netTask(void*) {
  int want = -1;
  uint32_t backoff = 1000, retryAt = 0;
  for (;;) {
    Cmd c;
    TickType_t wait = want < 0 ? portMAX_DELAY : 0;
    while (xQueueReceive(g_cmd, &c, wait) == pdTRUE) {
      want = c.index; wait = 0;
      backoff = 1000; retryAt = 0;
    }
    if (want < 0) {
      g_gen++;
      g_index = -1;
      g_paused = false;
      setPhase(RadioPhase::STOPPED);
      resetBuffer();
      continue;
    }
    if (!wifiConnected() || (int32_t)(millis() - retryAt) < 0) {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    g_index = want;
    uint32_t t0 = millis();
    bool byCommand = streamStation(want);
    if (!byCommand) {
      if (millis() - t0 > 60000) backoff = 1000;   // it played for a while: retry fast
      Serial.printf("[RADIO] retry in %lu ms (heap %lu)\n", (unsigned long)backoff,
                    (unsigned long)ESP.getFreeHeap());
      g_gen++;
      setPhase(RadioPhase::RETRYING);
      retryAt = millis() + backoff;
      backoff = backoff * 2 > 30000 ? 30000 : backoff * 2;
    }
  }
}

// ------------------------------------------------------------------ public API
void radioBegin() {
  g_cmd = xQueueCreate(4, sizeof(Cmd));
  g_sb = xStreamBufferCreate(RADIO_BUF_BYTES, 1);
  // TLS handshakes need a big stack
  xTaskCreatePinnedToCore(netTask, "radio_net", 8192, nullptr, 3, nullptr, 0);
  xTaskCreatePinnedToCore(decoderTask, "radio_dec", 6144, nullptr, 4, nullptr, 1);
  Serial.printf("[RADIO] %d stations configured\n", N_STATIONS);
}

void radioPlay(int index) {
  if (N_STATIONS == 0) return;
  if (index < 0) index = settingsGet().station;
  if (index < 0 || index >= N_STATIONS) index = 0;
  settingsSetStation(index);
  g_paused = false;
  g_index = index;
  Cmd c{index};
  xQueueSend(g_cmd, &c, pdMS_TO_TICKS(100));
  Serial.printf("[RADIO] play #%d %s\n", index, ATLAS_STATIONS[index].name);
}

void radioStop() {
  Cmd c{-1};
  xQueueSend(g_cmd, &c, pdMS_TO_TICKS(100));
}

void radioNext() {
  int i = g_index.load();
  if (i < 0) i = settingsGet().station;
  radioPlay((i + 1) % N_STATIONS);
}

void radioPrev() {
  int i = g_index.load();
  if (i < 0) i = settingsGet().station;
  radioPlay((i - 1 + N_STATIONS) % N_STATIONS);
}

void radioPause(bool p) {
  if (g_paused.exchange(p) != p) Serial.printf("[RADIO] %s\n", p ? "paused" : "resumed");
}

bool radioActive() { return g_phase.load() != RadioPhase::STOPPED || g_index.load() >= 0; }
bool radioPaused() { return g_paused.load(); }

RadioStatus radioStatus() {
  RadioStatus s;
  s.phase = g_phase.load();
  s.paused = g_paused.load();
  s.index = g_index.load();
  s.kbps = g_kbps.load();
  s.rate = g_rate.load();
  s.bufPct = (uint8_t)(xStreamBufferBytesAvailable(g_sb) * 100 / RADIO_BUF_BYTES);
  return s;
}
