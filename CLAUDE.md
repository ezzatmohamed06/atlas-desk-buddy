# Atlas – status for the next session

Original brief: [HANDOFF.md](HANDOFF.md) (hardware, pin map, rules). This file records what changed since.
**Rules from HANDOFF.md section 6 still apply** (no wiring changes without asking, volume cap, no 5 V on 3V3/GPIO).

## Verified on the hardware (2026-11-28)
- ESP32-D0WD-V3 rev 3.1, 4 MB flash, **PSRAM 0 bytes** (confirmed at runtime), CP210x on COM5.
- Rails measured OK after fixing a missing GND/3V3 link on the breadboard (modules had no ground).
- OLED answers at **0x3C**. INMP441 data is on the **left** slot; quiet room ≈ −60…−74 dBFS RMS.
  First ~1 s after mic power-up is a settling transient. BOOT button reads correctly.
- Free heap at boot ≈ 320 KB (largest block 110 KB) before Wi-Fi.

## Decisions made in this session
- Toolchain: pioarduino `55.03.313` = Arduino-ESP32 **3.3.13** / ESP-IDF 5.5.6. Arduino 4.0 (IDF 6.1)
  exists but is too new for the audio libraries. Libraries pinned exactly in `platformio.ini`.
- **Delivery:** user asked for the whole firmware at once instead of phase-by-phase.
- **AI path: laptop backend** (`backend/server.py`, FastAPI). ESP32 streams mic PCM over plain HTTP on
  the LAN (chunked POST), gets JSON (transcript, reply, intent), then GETs reply PCM. Keys stay on the
  laptop. Shared token in `secrets.h` / `backend/.env`. Each stage (STT/LLM/TTS) is any
  OpenAI-compatible API; defaults OpenAI. **Provider comparison (pricing, free tiers, EN/DE/AR quality)
  is still owed** before the user commits to a provider.
- **No audio-tools library:** radio decoding uses `arduino-libhelix` directly, output through our own
  `audio_out` (new `i2s_std` driver only). libhelix is **GPLv3** – fine for personal use, matters only
  if the firmware is distributed.
- Mic read as **stereo 32-bit, left slot taken in software** (proven on this board; avoids ESP32
  mono-slot quirks). DC-blocking high-pass + `MIC_GAIN_SHIFT` (+12 dB).
- **RADIO_DUCKED dropped:** half-duplex means the radio is fully paused during an assistant turn.
- Radio HTTPS uses `setInsecure()` (no cert validation) – acceptable because nothing secret is sent to
  public stream servers. Backend traffic is LAN-only HTTP with a token.
- HLS / playlists unsupported; BBC Radio 1 isn't available as a direct MP3 stream.
- Button: hold ≥350 ms = talk, tap = radio play/stop (or cancel assistant), double tap = next station.
- TZ assumed Germany (`TZ_INFO` in `src/config.h`).

## BLOCKER: brown-out when Wi-Fi starts (2026-11-28)
- Full firmware: `E BOD: Brownout detector was triggered` → reset loop, every boot, right at Wi-Fi start.
- Built with `-DATLAS_NO_WIFI` (env `PLATFORMIO_BUILD_FLAGS`): boots stable, chirp plays → Wi-Fi RF
  start-up current spikes are the cause. `WiFi.setTxPower(8.5 dBm)` did NOT fix it (RF calibration spike).
- Board currently runs the **no-Wi-Fi build**. Brown-out loop also made esptool uploads fail at
  921600 baud; `esptool --baud 230400 write-flash 0x0 .pio\build\atlas\firmware.factory.bin` worked.
- The loop also left the OLED holding the I2C bus; `displayBegin()` now does bus recovery (works).
- Do NOT disable the brown-out detector – the rail really sags and NVS/flash writes can corrupt.
- Next: user tries another USB port / short thick cable, then a 470–1000 µF cap at DevKit VIN–GND.

## Mic interference from the OLED (measured 2026-11-28)
- Quiet room, mic level after +12 dB gain: OLED lit/animating −8…−10 dBFS (steady ~85 Hz = panel
  refresh, plus 25/50/75 Hz = our 25 fps updates); lit but frozen −8; contrast 1 −15; **panel off −55**.
- Any OLED current change (off or blank) disturbs the mic for ~1.1 s before it settles at −55.
  Amp clock stop did the same → I2S0 now stops only after 3 s idle (`TX_IDLE_OFF_MS`).
- Workaround in firmware: `OLED_OFF_WHILE_LISTENING` blanks the panel from button press through
  LISTENING. Recording starts ~0.75 s after press, noise then ≈ −37 dBFS and falling.
- Real fix (user's call, wiring change): mic VDD/GND on their own jumpers straight to the DevKit 3V3
  and a separate GND pin, 100 nF (+10 µF) right at the mic pins, mic wires away from OLED wires.
- Tools: console `oled off|on|freeze|contrast N`, `rec N` prints overall + per-100 ms levels.
- Serial bridge test mode (`bridge` command + `backend/serial_bridge.py`) works without Wi-Fi.
- First real OpenAI call returned **401** – key in backend/.env is not a valid OpenAI key
  (user said they have no OpenAI account). Provider research done: Groq (free Whisper STT, TTS has
  no German, Saudi Arabic only), Gemini (free tier incl. TTS EN/DE/AR, but trains on free-tier data;
  TTS not on the OpenAI-compatible endpoint).

## AI provider: Gemini free tier (chosen 2026-11-28)
- `backend/.env`: GEMINI_API_KEY (user rotates the key – it was pasted in chat once).
- One multimodal call (audio in → JSON transcript/reply/intent) + native TTS (24 kHz PCM).
- Benchmark on real recordings: gemini-3.8-flash 503 (overloaded), 3.6/3.7-flash >20 s,
  3.5-flash ~20 s, **3.5-flash-lite 1.3 s, flash-lite-latest 1.1 s** → lite is default; retry +
  fallback chain + 10 s per-attempt cap in `server.with_fallback`. Turn ≈ 1.6 s + TTS 2.5 s.
- Tools: `check_ai.py` (key/models/text/TTS), `replay_test.py` (saved WAV through pipeline),
  `bench_models.py`, `laptop_voice.py` (laptop mic+speakers stand-in), `serial_bridge.py` (board).

## Character + hands-free (2026-11-28)
- **Speaker module is broken** (user) → bridge plays replies on the laptop (`--board-speaker` to undo).
- Mic: 4th-order 300 Hz high-pass (`MIC_HPF_HZ`) → OLED hum −9 → −37 dBFS, so the panel stays
  animated while listening (`OLED_OFF_WHILE_LISTENING = false`).
- OLED character (`ui_anim.*`, class `Buddy`): grid of 18×5 cells of **4×8 px** (1:2 like terminal
  cells – square pixels looked squashed). **Public repo = original "Atlas" robot** (antenna, round
  head, grille). The user's own board uses the Claude Code mascot from the git-ignored
  `src/character_mascot.inc` (Anthropic branding, deliberately NOT published).
  12 expressions; reacts locally to sound (listening / clap → surprised / sleepy after 45 s) and to
  `emotion` chosen by Gemini (`M:<name>` over the bridge, `emotion` in /turn JSON). Console: `face`.
- **Hands-free:** in bridge mode the board streams the mic continuously; `serial_bridge.py` does VAD
  (adaptive floor, start +10 dB/80 ms, end 800 ms < +6 dB, 300 ms pre-roll), mutes while
  thinking/speaking, and re-handshakes automatically when the board resets.
- Desktop shortcuts: **Atlas** (laptop mic/speakers) and **Atlas (board)** (USB bridge).
- **Dancing (live-only):** `backend/singing.py` = YAMNet (MediaPipe `yamnet.tflite` 4 MB,
  `ai-edge-litert` 2.4.1) every 0.25 s on the last 0.975 s. Positive = max(music/singing labels)
  ≥ 0.30 AND > Speech score; 3 hits in a row (0.75 s). Bridge sends `M:dancing:1500` every 0.5 s,
  and `M:neutral:1` to stop: 0.5 s below floor+9 dB (silence) or 3 negative evals. Start also
  needs ≥ 75 % of the last second ≥ floor+6 dB (room hiss alone reads as "Music" to YAMNet).
  Gemini's `dancing` reply emotion is mapped to `happy` (user: stop ≤ 1 s after music off).
  - Simulated with board room noise: song starts dance +0.8 s, stops +0.32 s after music off;
    5 speech clips + room noise never dance (`$SCRATCH/sim2.py`-style test, not in repo).
  - Unaccompanied singing on this mic (300 Hz HPF) is NOT recognised by YAMNet (reads as Speech
    0.2–0.5 + Chant); hand-tuned pitch rules failed too. Music playback works.
  - Utterances kept in `backend/recordings/` (newest 50, git-ignored) for tuning:
    `backend\.venv\Scripts\python.exe backend\singing.py <wav> -v`.

## Free-tier quota (2026-11-28)
- Gemini free tier: understanding models had quota left, but **TTS = 10 requests/day per model**
  (`GenerateRequestsPerDayPerProjectPerModel-FreeTier`), reset at midnight US Pacific. Quota is per
  project+model, so a new key in the same project does not help (don't game it with extra projects).
- `server.with_fallback` remembers per-day 429s (`exhausted_until`, from Google's retryDelay) and
  skips those models; `synthesize(text, lang)` then falls back to `windows_tts.ps1` (System.Speech,
  offline). Installed voices: English only (David, Zira, Hazel…). de/ar → text-only until the user
  adds Windows voices (Settings › Time & language › Speech › Add voices).

## Open source (2026-11-29)
- Published as GPL-3.0 (libhelix forces it). README.md + docs/atlas-faces.png (robot preview).
- Secret scan before publishing: only hit was a private claude.ai link in HANDOFF.md (removed).
  Private, git-ignored: backend/.env, include/secrets.h, include/stations.h, backend/recordings/,
  backend/last_*.wav, backend/models/, src/character_mascot.inc.

## Not done yet / open
- Hardware tests of the full firmware: audio out (`tone`, `sweep` – brown-out check at the cap),
  `rec` playback, Wi-Fi, radio 30-min soak, assistant end-to-end. Use the serial console (`help`).
- Speaker rating unknown → `VOLUME_CAP = 0.5` stays.
- Wake word (Phase 9 stretch), enclosure spec (Phase 11).

## Layout
- `src/` firmware modules (see the task table at the top of `src/main.cpp`).
- `include/secrets.h`, `include/stations.h` – git-ignored, copy from `*.example`.
- `backend/` – `run.ps1` starts it; `.env` git-ignored.
- `monitor.ps1` – serial monitor with echo for the console.
