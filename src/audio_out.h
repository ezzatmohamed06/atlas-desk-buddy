// I2S0 -> MAX98357A. Sole owner of the speaker. New i2s_std driver only.
#pragma once
#include <Arduino.h>

bool     audioOutBegin();
// Change the sample rate (no-op if unchanged). Callers must hold the lock.
void     audioOutSetRate(uint32_t hz);
uint32_t audioOutRate();

// Exclusive access for a producer (radio decoder, TTS, tones). Recursive.
bool     audioOutLock(TickType_t wait = portMAX_DELAY);
void     audioOutUnlock();

// Blocking writes. Volume (user volume * VOLUME_CAP) is applied here with a smooth ramp.
void     audioOutWriteMono(const int16_t* s, size_t n);
void     audioOutWriteStereo(const int16_t* lr, size_t frames);
void     audioOutSilence(uint32_t ms);

// Short sine with fade in/out (earcons and the Phase 3 tests). amp 0..1 before volume.
void     audioOutTone(float hz, uint32_t ms, float amp = 0.3f);
void     audioOutSweep(float f0, float f1, uint32_t ms, float amp = 0.3f);

uint16_t audioOutLevel();     // recent peak 0..32767 (after volume), decays
uint32_t audioOutIdleMs();    // ms since the speaker last received non-silent audio
void     audioOutIdleCheck(); // call often (loop): stops the I2S clocks after 300 ms idle
