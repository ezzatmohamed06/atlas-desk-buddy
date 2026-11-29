// Atlas – ESP32 voice assistant + internet radio
//
// Tasks (core / priority):
//   input      1/3  BOOT button gestures
//   display    1/1  OLED render ~25 fps
//   mic        1/5  I2S1 reader, half-duplex gate
//   radio_dec  1/4  libhelix MP3/AAC -> I2S0
//   radio_net  0/3  HTTP(S) stream -> ring buffer
//   assistant  0/2  push-to-talk turn against the laptop backend
//   wifi_wd    0/1  reconnect watchdog
//   loopTask   1/1  controller + serial console (this file)
//
// Button: hold = talk, tap = radio play/stop (or cancel the assistant), double tap = next station.

#include <Arduino.h>
#include "app_state.h"
#include "assistant.h"
#include "audio_out.h"
#include "config.h"
#include "display.h"
#include "input.h"
#include "mic_in.h"
#include "radio.h"
#include "wifi_mgr.h"

// ------------------------------------------------------------------ serial bridge
// Test mode without Wi-Fi: the mic is streamed over USB serial to backend/serial_bridge.py,
// which runs the same STT -> LLM -> TTS pipeline on the laptop. Entered with the `bridge`
// console command (switches the port to 921600 baud until reboot).
// Hands-free: once in bridge mode the mic is streamed CONTINUOUSLY ('A' frames); the laptop
// detects speech (VAD) and tells the board what is happening. BOOT still forces a turn.
// Frames device -> laptop: A5 5A <type> <len lo> <len hi> <payload>
//   'A' s16le 16 kHz mono audio (always), 'S' / 'E' BOOT pressed / released (push-to-talk).
// Lines laptop -> device: "S:LISTENING" / "S:PROCESSING" / "S:SPEAKING" / "S:IDLE" / "S:ERROR",
//   "M:<emotion>" (expression for the reply).
// Frames laptop -> device (same header): 'R' sample rate (u32 LE) = start of reply audio,
//   'P' s16le mono PCM chunk (device answers each with an empty 'K' ack = flow control),
//   'D' end of reply audio.
static constexpr uint32_t BRIDGE_BAUD = 921600;
static bool g_bridge = false, g_bridgeRec = false, g_bridgePlay = false;

static void bridgeFrame(char type, const void* data, uint16_t n) {
  static uint8_t f[5 + 1024];
  f[0] = 0xA5; f[1] = 0x5A; f[2] = (uint8_t)type; f[3] = n & 0xFF; f[4] = n >> 8;
  if (n) memcpy(f + 5, data, n);
  Serial.write(f, 5 + n);          // one call = atomic w.r.t. log prints from other tasks
}

static void bridgeInput(InputEvent ev) {
  // the mic already streams; BOOT just marks a forced utterance for the laptop
  if (ev == InputEvent::HOLD_START && !g_bridgeRec) {
    appStateSet(AppState::LISTENING);
    bridgeFrame('S', nullptr, 0);
    g_bridgeRec = true;
  } else if (ev == InputEvent::HOLD_END && g_bridgeRec) {
    bridgeFrame('E', nullptr, 0);
    g_bridgeRec = false;
    appStateSet(AppState::PROCESSING);
  }
}

static void bridgePump() {
  if (!g_bridge) return;
  static int16_t pcm[512];
  size_t n;
  while ((n = micCaptureRead(pcm, 512, 0)) > 0) bridgeFrame('A', pcm, n * 2);
}

// Reply audio from the laptop, played on the device speaker (half-duplex gate keeps it out of
// the mic). The audio_out lock is held from 'R' to 'D' by this (loop) task.
static void bridgeRxFrame(char type, const uint8_t* p, size_t n) {
  if (type == 'R' && n == 4 && !g_bridgePlay) {
    uint32_t rate = p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
    audioOutLock();
    audioOutSetRate(rate);
    g_bridgePlay = true;
    appStateSet(AppState::SPEAKING);
  } else if (type == 'P' && g_bridgePlay) {
    audioOutWriteMono((const int16_t*)p, n / 2);
    bridgeFrame('K', nullptr, 0);
  } else if (type == 'D' && g_bridgePlay) {
    audioOutSilence(40);
    audioOutUnlock();
    g_bridgePlay = false;
    appStateSet(AppState::IDLE);
  }
}

static bool bridgeLine(const String& line) {
  if (g_bridge && line.startsWith("M:")) {           // emotion chosen by the AI
    // "M:<emotion>" or "M:<emotion>:<ms>" (the live singing detector sends short refreshes)
    String emo = line.substring(2);
    uint32_t ms = emo.equalsIgnoreCase("dancing") ? 12000 : 6000;
    int colon = emo.indexOf(':');
    if (colon > 0) { ms = emo.substring(colon + 1).toInt(); emo = emo.substring(0, colon); }
    displaySetEmotion(emo.c_str(), ms);
    return true;
  }
  if (!g_bridge || !line.startsWith("S:")) return false;
  String s = line.substring(2);
  if (s == "LISTENING") appStateSet(AppState::LISTENING);
  else if (s == "PROCESSING") appStateSet(AppState::PROCESSING);
  else if (s == "SPEAKING") appStateSet(AppState::SPEAKING);
  else if (s == "ERROR") appShowError("AI error");
  else appStateSet(AppState::IDLE);
  return true;
}

// ------------------------------------------------------------------ controller
static void handleInput(InputEvent ev) {
  displayPoke();
  if (g_bridge) { bridgeInput(ev); return; }
  switch (ev) {
    case InputEvent::HOLD_START:
      assistantStartTurn();
      break;
    case InputEvent::HOLD_END:
      assistantStopCapture();
      break;
    case InputEvent::TAP:
      if (assistantBusy()) assistantCancel();
      else if (radioActive()) radioStop();
      else radioPlay(-1);
      break;
    case InputEvent::DOUBLE_TAP:
      if (!assistantBusy()) radioNext();
      break;
  }
}

// ------------------------------------------------------------------ serial console
static void printStatus() {
  RadioStatus rs = radioStatus();
  Serial.printf("state %s | wifi %s rssi %d time %s | radio %s%s #%d %s %uk | vol %u (cap %.0f%%)\n",
                appStateName(appStateGet()), wifiConnected() ? "up" : "down", wifiRssi(),
                wifiTimeSynced() ? "ok" : "no", radioPhaseName(rs.phase), rs.paused ? "(paused)" : "",
                rs.index, rs.index >= 0 ? radioName(rs.index) : "-", rs.kbps, settingsGet().volume,
                VOLUME_CAP * 100);
  Serial.printf("heap free %lu, min free %lu, largest block %lu\n", (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMinFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
}

static void printTasks() {
  const char* names[] = {"input", "display", "mic", "radio_dec", "radio_net", "assistant", "wifi_wd", "loopTask"};
  for (const char* n : names) {
    TaskHandle_t t = xTaskGetHandle(n);
    if (t) Serial.printf("  %-10s stack free %u B\n", n, (unsigned)uxTaskGetStackHighWaterMark(t));
  }
}

static void micMonitor(uint32_t ms) {
  uint32_t end = millis() + ms;
  while ((int32_t)(millis() - end) < 0) {
    Serial.printf("mic %6.1f dBFS rms, peak %5u\n", micLevelDb(), micPeak());
    delay(250);
  }
}

static void recordAndPlay(uint32_t ms) {
  if (radioActive() || assistantBusy()) { Serial.println("stop the radio / assistant first"); return; }
  size_t n = MIC_RATE * ms / 1000;
  int16_t* buf = (int16_t*)malloc(n * 2);
  while (!buf && n > MIC_RATE / 2) { n /= 2; buf = (int16_t*)malloc(n * 2); }
  if (!buf) { Serial.println("not enough RAM"); return; }
  Serial.printf("recording %.1f s ... speak now\n", n / (float)MIC_RATE);
  appStateSet(AppState::LISTENING);
  audioOutTone(880, 60, 0.25f);      // same start sequence as push-to-talk
  audioOutTone(1320, 70, 0.25f);
  micCaptureBegin();                 // half-duplex gate skips the chirp + 250 ms tail
  size_t got = 0;
  uint32_t deadline = millis() + ms + 1000;
  while (got < n && (int32_t)(millis() - deadline) < 0) got += micCaptureRead(buf + got, n - got, pdMS_TO_TICKS(50));
  micCaptureEnd();
  double sq = 0;
  int pk = 0;
  for (size_t i = 0; i < got; i++) { sq += (double)buf[i] * buf[i]; pk = max(pk, abs((int)buf[i])); }
  double rms = got ? sqrt(sq / got) : 0;
  Serial.printf("recording level %.1f dBFS rms, peak %d\n", rms > 0 ? 20 * log10(rms / 32768.0) : -120.0, pk);
  Serial.print("per 100 ms:");
  for (size_t s = 0; s + 1600 <= got; s += 1600) {
    double q = 0;
    for (size_t i = s; i < s + 1600; i++) q += (double)buf[i] * buf[i];
    q = sqrt(q / 1600);
    Serial.printf(" %.0f", q > 0 ? 20 * log10(q / 32768.0) : -120.0);
  }
  Serial.println();
  Serial.printf("playing back %u samples (half-duplex: mic is gated while this plays)\n", (unsigned)got);
  appStateSet(AppState::SPEAKING);
  audioOutLock();
  audioOutSetRate(MIC_RATE);
  audioOutWriteMono(buf, got);
  audioOutSilence(50);
  audioOutUnlock();
  free(buf);
  appRefreshRestingState();
}

static void help() {
  Serial.println(
      "commands:\n"
      "  status | tasks | help\n"
      "  tone [hz] [ms]   sweep        (Phase 3 audio tests, volume-capped)\n"
      "  mic [s]          rec [s]      (Phase 4: levels / record + play back)\n"
      "  vol <0-100>      oled         (volume / OLED test pattern)\n"
      "  face [name]      (show an expression for 6 s; no name = list)\n"
      "  play [n] | stop | next | prev | stations\n"
      "  talk             (same as holding BOOT for 4 s - for testing without the button)\n"
      "  reboot");
}

static void handleCommand(String line) {
  line.trim();
  if (line.isEmpty()) return;
  if (bridgeLine(line)) return;
  if (line == "bridge") {
    if (radioActive()) radioStop();
    Serial.printf("BRIDGE %lu\n", (unsigned long)BRIDGE_BAUD);
    Serial.flush();
    delay(50);
    Serial.updateBaudRate(BRIDGE_BAUD);
    if (!g_bridge) micCaptureBegin();    // start the continuous mic stream
    g_bridge = true;
    return;
  }
  String cmd = line, arg;
  int sp = line.indexOf(' ');
  if (sp > 0) { cmd = line.substring(0, sp); arg = line.substring(sp + 1); arg.trim(); }
  cmd.toLowerCase();

  if (cmd == "help") help();
  else if (cmd == "status") printStatus();
  else if (cmd == "tasks") printTasks();
  else if (cmd == "tone") {
    float hz = arg.length() ? arg.toFloat() : 440;
    int sp2 = arg.indexOf(' ');
    uint32_t ms = sp2 > 0 ? arg.substring(sp2 + 1).toInt() : 1000;
    if (hz < 20 || hz > 20000) hz = 440;
    Serial.printf("tone %.0f Hz %lu ms\n", hz, (unsigned long)ms);
    audioOutTone(hz, ms);
  } else if (cmd == "sweep") {
    Serial.println("sweep 100 Hz -> 8 kHz, 4 s");
    audioOutSweep(100, 8000, 4000);
  } else if (cmd == "mic") micMonitor((arg.length() ? arg.toInt() : 5) * 1000);
  else if (cmd == "rec") recordAndPlay((arg.length() ? arg.toInt() : 3) * 1000);
  else if (cmd == "vol") {
    settingsSetVolume((uint8_t)constrain(arg.toInt(), 0, 100));
    Serial.printf("volume %u (effective %.0f%% of full scale)\n", settingsGet().volume,
                  settingsGet().volume * VOLUME_CAP);
  } else if (cmd == "face") {
    if (arg.isEmpty() || !displaySetEmotion(arg.c_str(), 6000)) {
      Serial.print("faces:");
      displayListEmotions();
    }
  } else if (cmd == "oled") {
    if (arg == "off") displaySetEnabled(false);
    else if (arg == "on") { displaySetEnabled(true); displaySetFrozen(false); }
    else if (arg == "freeze") displaySetFrozen(true);
    else if (arg.startsWith("contrast")) displaySetContrast((uint8_t)arg.substring(8).toInt());
    else displayRunTestPattern();
  }
  else if (cmd == "play") radioPlay(arg.length() ? arg.toInt() : -1);
  else if (cmd == "stop") radioStop();
  else if (cmd == "next") radioNext();
  else if (cmd == "prev") radioPrev();
  else if (cmd == "stations") {
    for (int i = 0; i < radioCount(); i++) Serial.printf("  %d: %s\n", i, radioName(i));
  } else if (cmd == "talk") {
    assistantStartTurn();
    delay(4000);
    assistantStopCapture();
  } else if (cmd == "reboot") ESP.restart();
  else Serial.printf("unknown command '%s' - type help\n", cmd.c_str());
}

static void pollConsole() {
  static String buf;
  // binary frame receiver (bridge mode only): A5 5A <type> <len lo> <len hi> <payload>
  static int16_t payload16[512];                 // int16-aligned for PCM
  uint8_t* payload = (uint8_t*)payload16;
  static uint8_t hdr[3];
  static int hdrN = 0;
  static bool inFrame = false, magic1 = false;
  static size_t need = 0, have = 0;

  while (Serial.available()) {
    if (inFrame && hdrN == 3) {      // payload: bulk read (per-byte reads are too slow for audio)
      size_t avail = Serial.available();
      size_t take = need - have < avail ? need - have : avail;
      have += Serial.read(payload + have, take);
      if (have == need) { bridgeRxFrame((char)hdr[0], payload, need); inFrame = false; }
      continue;
    }
    int b = Serial.read();
    if (inFrame) {
      if (hdrN < 3) {
        hdr[hdrN++] = (uint8_t)b;
        if (hdrN == 3) {
          need = hdr[1] | (hdr[2] << 8);
          have = 0;
          if (need > sizeof payload16) inFrame = false;               // corrupt: resync
          else if (need == 0) { bridgeRxFrame((char)hdr[0], payload, 0); inFrame = false; }
        }
        continue;
      }
      payload[have++] = (uint8_t)b;
      if (have == need) { bridgeRxFrame((char)hdr[0], payload, need); inFrame = false; }
      continue;
    }
    if (g_bridge && magic1) {
      magic1 = false;
      if (b == 0x5A) { inFrame = true; hdrN = 0; continue; }
    }
    if (g_bridge && b == 0xA5) { magic1 = true; continue; }
    char c = (char)b;
    if (c == '\r') continue;
    if (c == '\n') { handleCommand(buf); buf = ""; }
    else if (buf.length() < 80) buf += c;
  }
}

// ------------------------------------------------------------------ setup / loop
void setup() {
  Serial.setRxBufferSize(16384);     // bridge mode receives reply audio (flow-controlled, <= 8 KB)
  Serial.begin(115200);
  delay(200);
  Serial.println("\n\n===== Atlas =====");
  Serial.printf("%s rev %d, %lu MHz, flash %lu, PSRAM %lu\n", ESP.getChipModel(), ESP.getChipRevision(),
                (unsigned long)ESP.getCpuFreqMHz(), (unsigned long)ESP.getFlashChipSize(),
                (unsigned long)ESP.getPsramSize());
  settingsLoad();

  if (displayBegin()) displayStartTask();
  else Serial.println("[OLED] not found at 0x3C - continuing without display");

  if (!audioOutBegin()) Serial.println("[AUDIO] I2S0 init FAILED");
  if (!micBegin()) Serial.println("[MIC] I2S1 init FAILED");
  inputBegin();
  wifiBegin();
  radioBegin();
  assistantBegin();

  audioOutTone(660, 80, 0.2f);       // quiet "I'm alive" chirp
  audioOutTone(990, 100, 0.2f);
  appRefreshRestingState();
  help();
  printStatus();
}

void loop() {
  InputEvent ev;
  while (inputGet(ev)) handleInput(ev);
  bridgePump();
  pollConsole();
  audioOutIdleCheck();
  appTick();

  static uint32_t lastHeap = 0;
  if (millis() - lastHeap > 60000) {   // heap trend for the soak test
    lastHeap = millis();
    Serial.printf("[HEAP] free %lu, min %lu, largest %lu | state %s\n", (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)ESP.getMinFreeHeap(), (unsigned long)ESP.getMaxAllocHeap(),
                  appStateName(appStateGet()));
  }
  delay(10);
}
