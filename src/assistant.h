// Push-to-talk assistant client for the laptop backend (backend/server.py).
//
// Protocol (plain HTTP on the LAN, API keys stay on the laptop):
//   POST /turn  (Transfer-Encoding: chunked, body = s16le mono 16 kHz PCM, streamed live)
//        headers: X-Atlas-Token, X-Atlas-Session, X-Atlas-Mode, X-Atlas-Station,
//                 X-Atlas-Stations ("a|b|c"), X-Atlas-Volume
//     -> 200 JSON {transcript, reply, lang, intent:{type, station, value}, audio, audio_rate}
//   GET  <audio>  (HTTP/1.0) -> s16le mono PCM at audio_rate (X-Audio-Rate header), close-delimited
#pragma once
#include <Arduino.h>

void assistantBegin();
void assistantStartTurn();     // HOLD_START: pause radio, chirp, start streaming the mic
void assistantStopCapture();   // HOLD_END: finish upload, wait for the answer, speak it
void assistantCancel();        // TAP while busy: abort whatever is happening
bool assistantBusy();
