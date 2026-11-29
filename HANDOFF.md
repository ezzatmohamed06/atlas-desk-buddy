# Handoff: ESP32 "Atlas" voice assistant + internet radio

You are taking over an embedded project from a planning session. The hardware is designed and fully wired on a breadboard. The ESP32 is connected to this laptop by USB. **No application firmware exists yet.** Your job is to carry the project from Phase 2 onward: write the firmware incrementally, flash it, test it with me, and fix problems as they come up.

Act as my embedded systems engineer. Explain your technical decisions briefly. Prioritise reliability and electrical safety. Never invent component specifications. Clearly separate confirmed facts from assumptions. Tell me when my hardware can't realistically do something.

---

## 1. Project goal

A standalone desktop device on an ESP32 that connects to the internet over its built-in Wi-Fi and has two modes.

**Mode A: AI voice assistant.** I press push-to-talk (or, as a stretch goal, say a wake word). The device then:
- records my voice
- converts the speech to text (STT)
- sends the text to an LLM
- converts the reply to speech (TTS)
- plays the reply through the speaker
- handles follow-up questions in the same conversation

Other requirements:
- The OLED shows animated eyes and the current state: idle, listening, processing, speaking or error.
- The assistant must never react to its own audio output.
- Languages: English, German and Arabic, ideally.

**Mode B: internet radio.** It plays several stations that I can configure. The OLED shows the station name, playback status, volume and an audio visualiser. Voice commands control the radio, for example: "play the radio", "stop", "next/previous station", "volume up", "play BBC Radio 1", "switch to assistant mode". When I activate the assistant during playback, the radio ducks or pauses, the request is handled, and the radio resumes.

---

## 2. Hardware (as wired — do not change wiring without asking me)

| Part | Status |
|---|---|
| ESP32-WROOM-32 DevKit, Micro-USB (assumed DOIT DevKit V1, 30-pin, **no PSRAM**) | Assumed: verify with esptool |
| INMP441 I²S MEMS microphone | Assumed |
| MAX98357A I²S Class-D mono amp (Adafruit-style, SD pin has an on-board pull-up) | Assumed |
| SSD1306 I²C OLED, pins GND-VCC-SCL-SDA (assumed 128×64, address 0x3C) | Assumed: verify with an I²C scan |
| Speaker | **Impedance and wattage unknown.** Cap the volume until I confirm. |
| nRF24L01+, 2 × red modules (probably MCP4725) | **Not used, not connected** |

**Do not assume PSRAM or ESP32-S3 features.**

### Pin map

| Module pin | ESP32 | Function |
|---|---|---|
| MAX98357A LRC | GPIO25 | I2S0 WS (TX to amp) |
| MAX98357A BCLK | GPIO26 | I2S0 BCLK |
| MAX98357A DIN | GPIO27 | I2S0 DOUT |
| MAX98357A GAIN, SD | not connected | 9 dB gain, amp always on, output (L+R)/2 |
| MAX98357A VIN / GND | 5 V (DevKit VIN) / GND | power |
| INMP441 SCK | GPIO32 | I2S1 BCLK (RX from mic) |
| INMP441 WS | GPIO33 | I2S1 WS |
| INMP441 SD | GPIO13 | I2S1 DIN. **Enable the internal pull-down** (the datasheet recommends a pull-down on SD) |
| INMP441 L/R | GND | mic sends on the **left** slot |
| INMP441 VDD / GND | 3V3 / GND | power (3.3 V only) |
| SSD1306 SDA / SCL | GPIO21 / GPIO22 | I²C, 400 kHz |
| SSD1306 VCC / GND | 3V3 / GND | power |
| On-board BOOT button | GPIO0 | **push-to-talk**: active low, read only after boot |

Power and decoupling:
- One 5 V USB supply powers everything, with one common ground.
- 2 × 100 µF electrolytic in parallel plus 100 nF across the 5 V rail at the amp.
- 100 nF across the 3V3 rail.
- Because the bulk capacitance is small (200 µF), **cap the software volume at about 50–60 %** until we've tested for brownouts.

Pins to keep free:
- GPIO6–11: SPI flash.
- GPIO12: strapping pin; high at boot breaks the boot.
- GPIO2, 5, 15: strapping pins.
- GPIO1 and 3: USB serial.
- GPIO34–39: input-only, no pull resistors.
- GPIO14: outputs PWM during boot.

(The original design sheet with diagrams was kept in a private project and is not part of this repository.)

---

## 3. Decisions already made (keep them unless you find a hard reason, and tell me)

1. **Two separate I²S peripherals.**
   - I2S0 drives the amp at 44.1/48 kHz for radio and 16–24 kHz for TTS.
   - I2S1 reads the mic at 16 kHz with 32-bit slots, mono-left. The 24-bit sample is MSB-aligned, so shift it down in software.
   - The INMP441 needs 64 BCLK cycles per frame.
2. **One I²S API only.** Use ESP-IDF 5.x's current driver, `driver/i2s_std.h` (what Arduino-ESP32 3.x builds on). **Never mix it with the legacy `driver/i2s.h`**: the two conflict at run time. Every audio library you pick must use the same driver, or let us feed it our own I²S output.
3. **No wake word during radio playback.** It isn't realistic here:
   - the mic hears the speaker louder than me
   - there's no echo-cancellation reference
   - RAM and CPU are already spent on decoding and Wi-Fi

   Push-to-talk on GPIO0 works in every mode. A wake word in idle mode only ("Hey Atlas") is a Phase 9 stretch goal. Espressif WakeNet needs PSRAM, so the candidate is a small custom TFLite Micro / Edge Impulse model.
4. **Half-duplex audio.** While the speaker plays, plus a short tail afterwards, mic input is ignored. That is how the assistant avoids hearing itself.
5. **The cloud AI path is still open.**
   - The ESP32 can call STT, LLM and TTS APIs directly over HTTPS. Each TLS session needs tens of KB of RAM, and the API keys would live on the device.
   - The alternative is a small backend on this laptop (later a Raspberry Pi or a cloud function) that does STT → LLM → TTS in one request.
   - Before Phase 7, compare current pricing, free tiers, latency and EN/DE/AR quality for OpenAI, Google Gemini and practical alternatives, separating paid from free. Then recommend one option. I lean towards low cost and responsiveness.
6. **Credentials.** Wi-Fi details, API keys and the station list never go into source code committed to git. Use a git-ignored `secrets.h` / `.env`, or NVS with a provisioning step.
7. **Arabic on the OLED is limited.** There's no glyph shaping, so show icons or Latin text on screen. Spoken Arabic is fine.

---

## 4. Development environment

- I prefer **PlatformIO** (CLI is fine) with the Arduino framework on **Arduino-ESP32 3.x**, i.e. ESP-IDF 5.x underneath.
- Check what is current before relying on it. As of the planning session, the official PlatformIO `espressif32` platform lagged behind Arduino 3.x and the `pioarduino` platform fork was the usual way to get it.
- Choose the toolchain, then **pin exact versions** in `platformio.ini` for the platform and every library.
- Check every library against the official repos and docs for no-PSRAM ESP32 support and the I²S API it uses.
- Candidates to evaluate:
  - radio and decoding: `pschatzmann/arduino-audio-tools` with libhelix MP3/AAC
  - OLED: U8g2 or Adafruit SSD1306
  - JSON: ArduinoJson 7
  - `schreibfaul1/ESP32-audioI2S`: recent versions appear to target PSRAM boards, so verify before using it
- Use a modular structure, roughly:

  ```
  src/
    main.cpp
    app_state.*
    audio_out.*
    mic_in.*
    wifi_mgr.*
    radio.*
    assistant.*
    display.*
    ui_anim.*
    input.*
    config.*
  ```

- Use a FreeRTOS task per subsystem, with ring buffers between them.
- Drive the operating modes with a state machine: IDLE, LISTENING, PROCESSING, SPEAKING, RADIO_PLAYING, RADIO_DUCKED, ERROR.
- Log free heap and minimum free heap at each state transition.

---

## 5. Start here

1. **Explore the laptop.**
   - Find the serial port. Install the USB-serial driver (CP210x or CH340) if it's missing.
   - Confirm PlatformIO / esptool are available. Install them if needed, telling me what you install.
2. **Verify the board.**
   - Run `esptool.py chip_id` and `flash_id` (or equivalents).
   - Report chip revision, flash size and whether PSRAM is present.
   - If the hardware differs from Section 2, stop and tell me.
3. **Ask me** whether I measured the rails before powering up: VIN ≈ 4.6–5.1 V and 3V3 ≈ 3.2–3.4 V. If I haven't, give me the quick multimeter check first.
4. Create the project skeleton, `.gitignore` and `secrets.h.example`, and initialise git.
5. Then work through the phases below **one at a time**. For each phase:
   - write complete, compiling code
   - build and flash it yourself
   - read the serial monitor
   - tell me exactly what I should see or hear
   - wait for my confirmation before moving on

   If something fails, troubleshoot from the logs before asking me to touch the wiring.

### Phases

- **Phase 2 – OLED.**
  - Run an I²C scan, report the address and fix it if it's 0x3D.
  - Show a test pattern and the "Atlas" eyes in the idle state.
- **Phase 3 – Audio out.**
  - Play a 440 Hz sine on I2S0 at low volume, then a sweep.
  - Confirm sound with no clicks, and that the ESP32 doesn't brown-out-reset at the volume cap.
- **Phase 4 – Microphone.**
  - Read I2S1 and print RMS/peak levels for silence, speech and a clap.
  - Then record 3 s and play it back through the speaker, at low volume and half-duplex.
- **Phase 5 – Wi-Fi.**
  - Connect using stored credentials, reconnect automatically, show status on the OLED.
  - Sync time with NTP (needed for TLS).
- **Phase 6 – Internet radio.**
  - MP3 stream first, HTTP then HTTPS, with a configurable station list.
  - Use BOOT to play/stop for now. Show station name, volume and a simple visualiser (VU or a few-band level).
  - Measure heap and stream stability over 30 minutes.
- **Phase 7 – Assistant pipeline.**
  - Start with the AI-service comparison and recommendation, and wait for my choice.
  - Then build push-to-talk → record → STT → LLM → TTS → playback, with conversation context.
- **Phase 8 – Voice commands and mode switching.**
  - Parse intents (radio control, volume, station by name, mode switch). The LLM can return structured intents.
  - Duck the radio during assistant interactions.
- **Phase 9 – Polish.**
  - OLED animations for all states, the visualiser, and the optional idle-only wake-word experiment with an honest accuracy report.
- **Phase 10 – Optimisation.**
  - Memory, task priorities and stack sizes, watchdogs, error recovery, long-run soak test.
- **Phase 11 – Enclosure.**
  - Write a hardware layout spec for a SOLIDWORKS enclosure I'll 3D-print: board footprints, mounting, mic and speaker acoustic ports, OLED window, USB access, ventilation, and keeping the mic away from the speaker.

---

## 6. Rules

- Don't recommend buying hardware unless it's necessary or a big improvement. Say why when you do.
- Never connect either amp output (OUT+ / OUT−) to GND. Never put 5 V on the 3V3 rail or any GPIO.
- Keep the volume cap until I've told you the speaker's rating.
- Keep this file updated as `HANDOFF.md` / `CLAUDE.md` in the repo when decisions change, so the next session can pick up.
