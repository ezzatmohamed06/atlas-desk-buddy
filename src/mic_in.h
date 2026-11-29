// I2S1 <- INMP441, 16 kHz. Runs continuously (no start-up transient per turn);
// samples are only captured while capture is on AND the speaker has been quiet
// for MIC_TAIL_MS (half-duplex: the assistant can never hear itself).
#pragma once
#include <Arduino.h>

bool   micBegin();
void   micCaptureBegin();                  // flush + start capturing
void   micCaptureEnd();
size_t micCaptureRead(int16_t* dst, size_t maxSamples, TickType_t wait);
float  micLevelDb();                       // RMS dBFS of the last block (after gain)
uint16_t micPeak();                        // peak 0..32767 of the last block (after gain)
