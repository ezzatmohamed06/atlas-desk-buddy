# Atlas – an AI desk buddy on an ESP32

Atlas is a little robot that lives on a 128×64 OLED on your desk. Talk to it – no button needed –
and it answers out loud, in **English, German or Arabic**, while its face reacts: happy, laughing,
in love, surprised, confused, thinking, sad, angry, sleepy… Play music and it **dances**, and it
stops within a second when the music does.

![Atlas expressions: neutral, happy, love, surprised, sleepy, angry](docs/atlas-faces.png)

It is a hobby project: an ESP32 with a MEMS microphone and an OLED, plus a small Python backend on
a laptop that does the AI part with Google Gemini.

## Features

- **Hands-free conversation** – voice activity detection with pre-roll, follow-up questions keep context
- **Animated character** – 13 expressions, blinking, glancing, walking around, jumping; reacts to
  sound on its own (listens when you talk, startles at a clap, falls asleep when it's quiet)
- **Emotions from the AI** – every reply comes with an expression chosen by the language model
- **Dances to music** – live music/singing detection with Google's YAMNet sound classifier
- **Voice commands** – radio play/stop/next, station by name, volume (the radio needs board Wi-Fi)
- **Internet radio** (firmware) – MP3/AAC over HTTP/HTTPS with a level visualiser
- **Free-tier friendly** – falls back to faster models when one is busy, and to an offline Windows
  voice when the free text-to-speech quota is used up
- **Desktop shortcuts** – start everything with a double-click

## How it works

```
 INMP441 mic ──I²S──► ESP32 ──USB serial (921600 baud)──► laptop: backend/serial_bridge.py
 SSD1306 OLED ◄─I²C── (character,                          ├─ voice activity detection
                       expressions)                         ├─ YAMNet music detector (local)
                                                            ├─ Gemini: audio → transcript + reply
                                                            │          + emotion + command (JSON)
                                                            └─ Gemini TTS (or Windows voice) → speakers
```

The firmware also contains a **Wi-Fi mode** (board talks to `backend/server.py` over HTTP on your
LAN, no USB needed) – see *Known limitations*.

## Hardware

| Part | Notes |
|---|---|
| ESP32-WROOM-32 DevKit (no PSRAM needed) | tested on ESP32-D0WD-V3 rev 3.1, 4 MB flash |
| INMP441 I²S MEMS microphone | L/R pin to GND (left slot) |
| SSD1306 128×64 I²C OLED | address 0x3C |
| MAX98357A I²S amplifier + speaker | optional (replies can play on the laptop instead) |

| Module pin | ESP32 |
|---|---|
| MAX98357A LRC / BCLK / DIN | GPIO25 / 26 / 27, VIN 5 V |
| INMP441 SCK / WS / SD | GPIO32 / 33 / 13, VDD 3.3 V |
| SSD1306 SDA / SCL | GPIO21 / 22, VCC 3.3 V |
| Push-to-talk | on-board BOOT button (GPIO0) |

Power tips learned the hard way: give the mic its own 3.3 V/GND wires straight to the DevKit with a
100 nF capacitor at its pins (the OLED's refresh current otherwise hums into the mic), and use a
short, thick USB cable or a 470–1000 µF capacitor across VIN–GND (Wi-Fi start-up can brown out the
board on weak supplies). See [HANDOFF.md](HANDOFF.md) for the full design notes.

## Setup

You need [PlatformIO](https://platformio.org/) (CLI is fine), Python 3.13 and a free
[Gemini API key](https://aistudio.google.com/).

**1. Firmware**

```powershell
copy include\secrets.h.example include\secrets.h      # Wi-Fi + backend address (Wi-Fi mode only)
copy include\stations.h.example include\stations.h    # radio stations
$env:PLATFORMIO_BUILD_FLAGS="-DATLAS_NO_WIFI"         # USB-bridge build (recommended to start)
pio run -t upload
```

**2. Backend**

```powershell
cd backend
python -m venv .venv
.venv\Scripts\pip install -r requirements.txt
copy .env.example .env        # then put your GEMINI_API_KEY in .env
mkdir models
curl -L -o models\yamnet.tflite https://storage.googleapis.com/mediapipe-models/audio_classifier/yamnet/float32/1/yamnet.tflite
.venv\Scripts\python check_ai.py   # checks the key, models and voice
```

**3. Run**

```powershell
backend\.venv\Scripts\python.exe backend\serial_bridge.py COM5
```

Then just talk to Atlas. Other tools in `backend/`: `laptop_voice.py` (laptop mic + speakers,
no board), `replay_test.py`, `bench_models.py`, `singing.py <file.wav> -v`.
The serial console (`monitor.ps1`) has test commands – type `help` (`face love`, `tone`, `rec`, …).

## Known limitations

- **Wi-Fi mode** is written but untested end-to-end: on the author's breadboard the ESP32 browns out
  when the Wi-Fi radio starts, so Atlas currently runs over the USB bridge.
- Unaccompanied singing is not reliably detected on the board mic (music is).
- Gemini's free tier allows only ~10 text-to-speech replies per model per day; after that the
  offline Windows voice is used (install German/Arabic voices in Windows settings for those).
- The free tier of Gemini may use your requests to improve Google's products.

## Licence

**GPL-3.0** (see [LICENSE](LICENSE)) – required because the radio uses
[arduino-libhelix](https://github.com/pschatzmann/arduino-libhelix) (GPL-3.0).
Other components: [U8g2](https://github.com/olikraus/u8g2) (BSD-2-Clause),
[ArduinoJson](https://arduinojson.org/) (MIT), YAMNet model (Apache-2.0, downloaded separately,
not included), Google Gemini API (Google's terms).
