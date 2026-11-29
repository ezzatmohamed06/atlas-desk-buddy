#include "assistant.h"
#include <atomic>
#include <WiFi.h>
#include <ArduinoJson.h>
#include "app_state.h"
#include "audio_out.h"
#include "config.h"
#include "display.h"
#include "mic_in.h"
#include "radio.h"
#include "wifi_mgr.h"
#include "secrets.h"

enum class ACmd : uint8_t { START, STOP, CANCEL };

static QueueHandle_t g_q;
static std::atomic<bool> g_busy{false};
static uint32_t g_session = 0, g_lastTurn = 0;

// ------------------------------------------------------------------ small HTTP helpers
static bool writeAll(NetworkClient& c, const void* d, size_t n) {
  const uint8_t* p = (const uint8_t*)d;
  uint32_t t0 = millis();
  while (n) {
    size_t w = c.write(p, n);
    if (w == 0) {
      if (!c.connected() || millis() - t0 > 3000) return false;
      vTaskDelay(1);
      continue;
    }
    p += w; n -= w; t0 = millis();
  }
  return true;
}

static bool sendChunk(NetworkClient& c, const void* d, size_t n) {
  char h[12];
  int hl = snprintf(h, sizeof h, "%X\r\n", (unsigned)n);
  return writeAll(c, h, hl) && writeAll(c, d, n) && writeAll(c, "\r\n", 2);
}

// true if the user aborted (TAP) or started a new turn (barge-in). START stays queued.
static bool userAborted() {
  ACmd c;
  if (xQueuePeek(g_q, &c, 0) != pdTRUE) return false;
  if (c == ACmd::START) return true;
  xQueueReceive(g_q, &c, 0);
  return c == ACmd::CANCEL;
}

static bool readLine(NetworkClient& c, String& out, uint32_t deadline) {
  out = "";
  while ((int32_t)(millis() - deadline) < 0) {
    while (c.available()) {
      char ch = (char)c.read();
      if (ch == '\n') { out.trim(); return true; }
      if (out.length() < 512) out += ch;
    }
    if (!c.connected()) return false;
    if (userAborted()) return false;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  return false;
}

struct Head { int status = 0; long length = -1; uint32_t audioRate = 0; };

static bool readHead(NetworkClient& c, Head& h, uint32_t deadline) {
  String line;
  if (!readLine(c, line, deadline)) return false;
  int sp = line.indexOf(' ');
  h.status = sp > 0 ? line.substring(sp + 1).toInt() : 0;
  while (readLine(c, line, deadline)) {
    if (line.isEmpty()) return true;
    int colon = line.indexOf(':');
    if (colon < 0) continue;
    String k = line.substring(0, colon); k.toLowerCase();
    String v = line.substring(colon + 1); v.trim();
    if (k == "content-length") h.length = v.toInt();
    else if (k == "x-audio-rate") h.audioRate = v.toInt();
  }
  return false;
}

// ------------------------------------------------------------------ intents
static void applyVolume(int v) {
  v = constrain(v, 0, 100);
  settingsSetVolume((uint8_t)v);
  Serial.printf("[ASSIST] volume -> %d\n", v);
}

// Intents that must happen before the reply is spoken (so the reply uses the new volume,
// or the radio is gone). Returns false if the radio must NOT be resumed afterwards.
static void applyIntentBefore(const char* type, int value, bool& resumeRadio) {
  int vol = settingsGet().volume;
  if (!strcmp(type, "volume_up"))        applyVolume(vol + VOLUME_STEP);
  else if (!strcmp(type, "volume_down")) applyVolume(vol - VOLUME_STEP);
  else if (!strcmp(type, "volume_set"))  applyVolume(value);
  else if (!strcmp(type, "radio_stop") || !strcmp(type, "assistant_mode")) {
    radioStop();
    resumeRadio = false;
  }
}

static void applyIntentAfter(const char* type, const char* station, bool& resumeRadio) {
  if (!strcmp(type, "radio_play")) {
    if (radioActive()) resumeRadio = true;      // already on: just resume
    else radioPlay(-1);
  } else if (!strcmp(type, "radio_station")) {
    int i = radioFind(station);
    if (i >= 0) { radioPlay(i); resumeRadio = false; }
    else Serial.printf("[ASSIST] unknown station \"%s\"\n", station ? station : "");
  } else if (!strcmp(type, "radio_next")) { radioNext(); resumeRadio = false; }
  else if (!strcmp(type, "radio_prev"))   { radioPrev(); resumeRadio = false; }
}

// ------------------------------------------------------------------ reply playback
static bool playReply(const char* path, uint32_t rate) {
  NetworkClient c;
  if (!c.connect(BACKEND_HOST, BACKEND_PORT, 3000)) return false;
  char req[256];
  int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nX-Atlas-Token: %s\r\n\r\n",
                   path, BACKEND_HOST, BACKEND_TOKEN);
  if (!writeAll(c, req, n)) return false;
  Head h;
  if (!readHead(c, h, millis() + 20000) || h.status != 200) {
    Serial.printf("[ASSIST] audio GET failed (HTTP %d)\n", h.status);
    return false;
  }
  if (h.audioRate) rate = h.audioRate;

  static int16_t pcm[4096];                      // 8 KB: prebuffer ~170 ms at 24 kHz
  uint8_t* buf = (uint8_t*)pcm;
  const size_t cap = sizeof pcm;
  size_t have = 0;
  bool prebuf = true, done = false;

  audioOutLock();
  audioOutSetRate(rate);
  while (true) {
    if (userAborted()) { Serial.println("[ASSIST] speech interrupted"); break; }
    int a = c.available();
    if (a > 0 && have < cap) {
      int r = c.read(buf + have, (size_t)a < cap - have ? (size_t)a : cap - have);
      if (r > 0) have += r;
    } else if (a <= 0) {
      if (!c.connected()) done = true;
      else if (prebuf || have < 2) vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (prebuf && (have >= cap || done)) prebuf = false;
    if (!prebuf) {
      size_t even = have & ~(size_t)1;
      if (even >= 1024 || (done && even)) {
        audioOutWriteMono(pcm, even / 2);
        memmove(buf, buf + even, have - even);
        have -= even;
      }
    }
    if (done && have < 2) break;
  }
  audioOutSilence(40);
  audioOutUnlock();
  return true;
}

// ------------------------------------------------------------------ one conversation turn
static void runTurn() {
  g_busy = true;
  const char* err = nullptr;
  bool resumeRadio = radioActive() && !radioPaused();
  if (resumeRadio) radioPause(true);
  if (!g_session || millis() - g_lastTurn > SESSION_IDLE_MS) {
    g_session = esp_random();
    Serial.printf("[ASSIST] new conversation %08lX\n", (unsigned long)g_session);
  }
  appStateSet(AppState::LISTENING);

  NetworkClient cli;
  String body;
  static int16_t pcm[512];
  size_t samples = 0;
  bool aborted = false;
  JsonDocument doc;

  if (!wifiConnected()) { err = "No Wi-Fi"; goto finish; }

  // earcon; the mic gate keeps it out of the recording (half-duplex tail)
  audioOutTone(880, 60, 0.25f);
  audioOutTone(1320, 70, 0.25f);

  if (!cli.connect(BACKEND_HOST, BACKEND_PORT, 3000)) { err = "Backend offline"; goto finish; }
  cli.setNoDelay(true);
  {
    String names;
    for (int i = 0; i < radioCount(); i++) { if (i) names += '|'; names += radioName(i); }
    RadioStatus rs = radioStatus();
    String hdr;
    hdr.reserve(512);
    hdr += "POST /turn HTTP/1.1\r\nHost: "; hdr += BACKEND_HOST;
    hdr += "\r\nContent-Type: application/octet-stream\r\nTransfer-Encoding: chunked";
    hdr += "\r\nX-Atlas-Token: "; hdr += BACKEND_TOKEN;
    char sid[12]; snprintf(sid, sizeof sid, "%08lX", (unsigned long)g_session);
    hdr += "\r\nX-Atlas-Session: "; hdr += sid;
    hdr += "\r\nX-Atlas-Mode: "; hdr += resumeRadio ? "radio" : "assistant";
    hdr += "\r\nX-Atlas-Station: "; hdr += rs.index >= 0 ? radioName(rs.index) : "";
    hdr += "\r\nX-Atlas-Stations: "; hdr += names;
    hdr += "\r\nX-Atlas-Volume: "; hdr += settingsGet().volume;
    hdr += "\r\nConnection: close\r\n\r\n";
    if (!writeAll(cli, hdr.c_str(), hdr.length())) { err = "Backend offline"; goto finish; }
  }

  // ---- stream the microphone while the button is held
  {
    micCaptureBegin();
    uint32_t t0 = millis();
    bool stopped = false;
    while (true) {
      ACmd c;
      if (xQueueReceive(g_q, &c, 0) == pdTRUE) {
        if (c == ACmd::STOP) stopped = true;
        else if (c == ACmd::CANCEL) aborted = true;
      }
      size_t n = micCaptureRead(pcm, 512, pdMS_TO_TICKS(20));
      if (n) {
        if (!sendChunk(cli, pcm, n * 2)) { err = "Upload failed"; break; }
        samples += n;
      }
      if (stopped || aborted) break;
      if (millis() - t0 > MAX_RECORD_MS) { Serial.println("[ASSIST] max recording length"); break; }
    }
    micCaptureEnd();
    size_t n;
    while (!err && (n = micCaptureRead(pcm, 512, 0)) > 0) {
      if (!sendChunk(cli, pcm, n * 2)) err = "Upload failed";
      samples += n;
    }
  }
  if (err) goto finish;
  if (aborted || samples * 1000 / MIC_RATE < MIN_RECORD_MS) {
    Serial.printf("[ASSIST] discarded (%lu ms recorded)\n", (unsigned long)(samples * 1000 / MIC_RATE));
    goto finish;                                  // closing the socket aborts the request
  }
  Serial.printf("[ASSIST] sent %.1f s of audio\n", samples / (float)MIC_RATE);
  if (!writeAll(cli, "0\r\n\r\n", 5)) { err = "Upload failed"; goto finish; }

  // ---- wait for STT + LLM
  appStateSet(AppState::PROCESSING);
  {
    Head h;
    if (!readHead(cli, h, millis() + BACKEND_TIMEOUT_MS)) {
      if (userAborted()) { aborted = true; goto finish; }
      err = "No answer"; goto finish;
    }
    if (h.status == 401) { err = "Bad token"; goto finish; }
    if (h.status != 200) { Serial.printf("[ASSIST] HTTP %d\n", h.status); err = "Backend error"; goto finish; }
    long want = h.length > 0 && h.length < 8192 ? h.length : 8192;
    body.reserve(want);
    uint32_t deadline = millis() + 5000;
    while ((long)body.length() < want && (int32_t)(millis() - deadline) < 0) {
      if (cli.available()) body += (char)cli.read();
      else if (!cli.connected()) break;
      else vTaskDelay(pdMS_TO_TICKS(2));
    }
  }
  cli.stop();

  if (deserializeJson(doc, body)) { err = "Bad reply"; goto finish; }
  {
    const char* transcript = doc["transcript"] | "";
    const char* reply = doc["reply"] | "";
    const char* type = doc["intent"]["type"] | "none";
    const char* station = doc["intent"]["station"] | "";
    int value = doc["intent"]["value"] | 0;
    const char* audio = doc["audio"] | "";
    uint32_t rate = doc["audio_rate"] | 24000;
    const char* emotion = doc["emotion"] | "";
    if (*emotion) displaySetEmotion(emotion, 6000);
    Serial.printf("[ASSIST] heard: \"%s\"\n[ASSIST] reply: \"%s\"\n[ASSIST] intent: %s %s %d\n",
                  transcript, reply, type, station, value);

    if (!*transcript) { err = "Didn't catch that"; goto finish; }

    applyIntentBefore(type, value, resumeRadio);
    if (*audio) {
      appStateSet(AppState::SPEAKING);
      if (!playReply(audio, rate)) { err = "Audio failed"; goto finish; }
    }
    applyIntentAfter(type, station, resumeRadio);
  }

finish:
  cli.stop();
  micCaptureEnd();
  if (err) appShowError(err);
  if (resumeRadio && radioActive()) radioPause(false);
  g_lastTurn = millis();
  g_busy = false;
  if (!err) appRefreshRestingState();
  Serial.printf("[ASSIST] turn done | heap %lu, min %lu\n", (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMinFreeHeap());
}

static void assistantTask(void*) {
  for (;;) {
    ACmd c;
    xQueueReceive(g_q, &c, portMAX_DELAY);
    if (c == ACmd::START) runTurn();          // stray STOP/CANCEL are ignored
  }
}

void assistantBegin() {
  g_q = xQueueCreate(6, sizeof(ACmd));
  xTaskCreatePinnedToCore(assistantTask, "assistant", 8192, nullptr, 2, nullptr, 0);
}

static void post(ACmd c) { xQueueSend(g_q, &c, pdMS_TO_TICKS(50)); }
void assistantStartTurn()   { post(ACmd::START); }
void assistantStopCapture() { post(ACmd::STOP); }
void assistantCancel()      { post(ACmd::CANCEL); }
bool assistantBusy()        { return g_busy.load(); }
