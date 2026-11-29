// Internet radio: HTTP/HTTPS MP3 (+AAC/ADTS) streams -> libhelix -> audio_out
#pragma once
#include <Arduino.h>

struct Station { const char* name; const char* url; };

enum class RadioPhase : uint8_t { STOPPED, CONNECTING, BUFFERING, PLAYING, RETRYING };

struct RadioStatus {
  RadioPhase phase;
  bool paused;
  int index;            // current station, -1 if none
  uint16_t kbps;
  uint32_t rate;
  uint8_t bufPct;
};

void radioBegin();
void radioPlay(int index = -1);   // -1 = last used station
void radioStop();
void radioNext();
void radioPrev();
void radioPause(bool p);          // used by the assistant (half-duplex)
bool radioActive();               // not STOPPED (includes paused)
bool radioPaused();
RadioStatus radioStatus();
const char* radioPhaseName(RadioPhase p);

int radioCount();
const char* radioName(int i);
int radioFind(const char* name);  // case-insensitive, also partial match; -1 if not found
