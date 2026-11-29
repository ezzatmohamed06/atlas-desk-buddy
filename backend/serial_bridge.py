"""Serial-bridge test: ESP32 mic over USB -> the same STT -> LLM -> TTS pipeline as server.py.

Works without Wi-Fi on the ESP32. HANDS-FREE: the board streams its mic continuously and this
script detects when you start / stop talking (adaptive voice activity detection with 300 ms
pre-roll). Every utterance gets a reply + an expression on the OLED character. Holding BOOT
still forces a turn. The mic is ignored while Atlas thinks/talks (it must not answer itself).
The last utterance is saved as backend/last_recording.wav; replies play on the laptop speakers.
If the board resets, the bridge reconnects by itself.

Usage (close any other serial monitor first):
    backend\\.venv\\Scripts\\python.exe backend\\serial_bridge.py [COM5]
"""
import asyncio
from collections import deque
import math
import os
import re
import sys
import time
import wave
import io
import winsound

import serial

import server as S  # reuses config, prompts and API calls (needs backend/.env)
from singing import SingingDetector

args = [a for a in sys.argv[1:] if not a.startswith("--")]
PORT = args[0] if args else "COM5"
# Board speaker module is broken (2026-11-28): replies play on the laptop unless --board-speaker.
LAPTOP_SPEAKER = "--board-speaker" not in sys.argv
HERE = os.path.dirname(os.path.abspath(__file__))
BRIDGE_BAUD = 921600
DANCE_LOUD_DB = 6.0      # 'audible': this far above the room floor (start gate)
DANCE_KEEP_DB = 9.0      # 'still playing': this far above the floor keeps the dance going ...
DANCE_QUIET_S = 0.5      # ... and this long without it stops the dance
DANCE_LOUD_FRAC = 0.75   # most of the last second must be audible (room hiss alone reads as "Music")
QUIET_PREFIXES =("[FACE]", "[HEAP]", "[OLED]", "[STATE]", "[INPUT]")  # routine board logs
sys.stdout.reconfigure(encoding="utf-8")  # Arabic / German text in the console


def station_names() -> list[str]:
    path = os.path.join(HERE, "..", "include", "stations.h")
    try:
        with open(path, encoding="utf-8") as f:
            return re.findall(r'\{\s*"([^"]+)"\s*,\s*"', f.read())
    except OSError:
        return []


def handshake(s: serial.Serial) -> bool:
    """Puts the board into bridge mode (works whether it is at 115200 or already at 921600)."""
    for baud in (115200, BRIDGE_BAUD):  # second try: board already in bridge mode
        s.baudrate = baud
        time.sleep(0.2)
        s.reset_input_buffer()
        s.write(b"\nbridge\n")
        buf, deadline = b"", time.time() + 2.5
        while time.time() < deadline:
            buf += s.read(512)
            if b"BRIDGE 921600" in buf:
                time.sleep(0.1)
                s.baudrate = BRIDGE_BAUD
                s.reset_input_buffer()
                return True
    return False


def open_bridge() -> serial.Serial:
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = PORT, 115200, 0.1
    s.dtr = False
    s.rts = False
    s.open()
    try:
        s.set_buffer_size(rx_size=1 << 20)   # audio piles up while the AI answers
    except (AttributeError, serial.SerialException):
        pass
    if not handshake(s):
        raise SystemExit("ESP32 did not answer. Is the Atlas firmware running and every other "
                         "serial monitor closed? Press EN on the board and try again.")
    return s


class Parser:
    """Splits the byte stream into frames (A5 5A type len payload) and log text lines."""

    def __init__(self):
        self.buf = bytearray()
        self.text = bytearray()

    def feed(self, data: bytes):
        self.buf += data
        events = []
        while True:
            i = self.buf.find(b"\xA5\x5A")
            if i < 0:
                keep = 1 if self.buf.endswith(b"\xA5") else 0
                self._text(self.buf[: len(self.buf) - keep])
                del self.buf[: len(self.buf) - keep]
                break
            if i > 0:
                self._text(self.buf[:i])
                del self.buf[:i]
            if len(self.buf) < 5:
                break
            t, n = chr(self.buf[2]), self.buf[3] | (self.buf[4] << 8)
            if t not in "SAEK" or n > 1024:
                del self.buf[:2]
                continue
            if len(self.buf) < 5 + n:
                break
            events.append((t, bytes(self.buf[5 : 5 + n])))
            del self.buf[: 5 + n]
        return events

    def _text(self, b):
        self.text += b
        while b"\n" in self.text:
            line, _, rest = bytes(self.text).partition(b"\n")
            self.text = bytearray(rest)
            line = line.decode("utf-8", "replace").strip()
            if line and not line.startswith(QUIET_PREFIXES):
                print(f"    [esp32] {line}")


def send_state(s: serial.Serial, state: str):
    s.write(f"S:{state}\n".encode())


def frame(t: str, payload: bytes = b"") -> bytes:
    return b"\xA5\x5A" + t.encode() + len(payload).to_bytes(2, "little") + payload


def play_on_device(s: serial.Serial, parser: "Parser", pcm: bytes, rate: int) -> bool:
    """Streams reply PCM to the ESP32 speaker. Flow control: the board acks every chunk ('K')
    after writing it to I2S; at most WINDOW chunks are unacknowledged (fits its 16 KB RX buffer)."""
    CHUNK, WINDOW = 1024, 6
    s.write(frame("R", rate.to_bytes(4, "little")))
    inflight, pos, last_ack = 0, 0, time.time()
    while pos < len(pcm) or inflight > 0:
        while pos < len(pcm) and inflight < WINDOW:
            s.write(frame("P", pcm[pos:pos + CHUNK]))
            pos += CHUNK
            inflight += 1
        # read whatever arrived; s.read(256) would block for the full timeout on 5-byte acks
        waiting = s.in_waiting
        for t, _ in parser.feed(s.read(waiting if waiting else 1)):
            if t == "K":
                inflight -= 1
                last_ack = time.time()
        if time.time() - last_ack > 3:
            print("  ERROR: board stopped acknowledging audio")
            break
    s.write(frame("D"))
    return pos >= len(pcm)


def pcm_to_wav(pcm: bytes, rate: int) -> bytes:
    b = io.BytesIO()
    with wave.open(b, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return b.getvalue()


async def handle(pcm: bytes, history: list, stations: list[str], s: serial.Serial, parser: Parser):
    secs = len(pcm) / (S.MIC_RATE * 2)
    rms = S.pcm_rms(pcm)
    db = 20 * math.log10(rms / 32768) if rms > 0 else -120
    wav = S.to_wav(pcm)
    path = os.path.join(HERE, "last_recording.wav")
    with open(path, "wb") as f:
        f.write(wav)
    # keep the newest 50 utterances for tuning the singing detector (git-ignored, stays local)
    rec_dir = os.path.join(HERE, "recordings")
    os.makedirs(rec_dir, exist_ok=True)
    with open(os.path.join(rec_dir, time.strftime("%Y%m%d-%H%M%S") + ".wav"), "wb") as f:
        f.write(wav)
    for old in sorted(os.listdir(rec_dir))[:-50]:
        os.remove(os.path.join(rec_dir, old))
    print(f"\n  recorded {secs:.1f} s, level {db:.1f} dBFS RMS -> {path}")
    if secs < S.MIN_SECONDS or rms < S.SILENCE_RMS:
        print("  too short or too quiet - nothing sent to the AI")
        send_state(s, "IDLE")
        return

    send_state(s, "PROCESSING")
    t0 = time.monotonic()
    prompt = S.system_prompt("assistant", "", stations, "60")
    text, out, timings = await S.understand(pcm, history, prompt)
    t1 = time.monotonic()
    print(f"  heard   : {text!r}")
    if not text:
        print("  (no speech recognised)")
        send_state(s, "IDLE")
        return
    reply = str(out.get("reply") or "").strip()
    intent = S.clean_intent(out.get("intent"), stations)
    print(f"  reply   : {reply!r}")
    emotion = S.clean_emotion(out.get("emotion"))
    if emotion == "dancing":      # dancing is live-only (stops 0.5 s after the music) -> reply happy
        emotion = "happy"
    print(f"  intent  : {intent}   lang: {out.get('lang')}   emotion: {emotion}   ({t1 - t0:.1f} s)")
    s.write(f"M:{emotion}\n".encode())       # the character reacts while the reply plays
    history += [{"role": "user", "content": text}, {"role": "assistant", "content": reply}]
    del history[: -2 * S.HISTORY_TURNS]

    if reply:
        audio, rate = await S.synthesize(reply, str(out.get("lang") or ""))
        t2 = time.monotonic()
        print(f"  speech  : {len(audio) / (rate * 2):.1f} s of audio at {rate} Hz ({t2 - t1:.1f} s), "
              f"total {t2 - t0:.1f} s")
        if LAPTOP_SPEAKER:
            send_state(s, "SPEAKING")
            winsound.PlaySound(pcm_to_wav(audio, rate), winsound.SND_MEMORY)
        else:
            play_on_device(s, parser, audio, rate)   # board sets SPEAKING / IDLE itself
            return
    send_state(s, "IDLE")


class Vad:
    """Voice activity detection on the board's 16 kHz stream, in 20 ms frames.

    Adaptive noise floor (the board mic sits at ~ -37 dBFS with the OLED animating), start when
    the level is START_DB above it for 80 ms, stop after 800 ms below END_DB. 300 ms pre-roll so
    the first syllable isn't cut off."""
    FRAME = 640                 # bytes = 320 samples = 20 ms
    START_DB, END_DB = 10.0, 6.0
    START_FRAMES, END_FRAMES, PRE_FRAMES = 4, 40, 15
    MIN_VOICED, MAX_FRAMES = 10, 750          # >= 200 ms of voice, <= 15 s

    def __init__(self):
        self.floor = None
        self.pending = bytearray()
        self.pre: list[bytes] = []
        self.active = False
        self.buf = bytearray()
        self.above = self.silence = self.voiced = self.frames = 0

    def reset(self):
        self.pending.clear(); self.pre.clear()
        self.active = False; self.buf = bytearray()
        self.above = self.silence = self.voiced = self.frames = 0

    def feed(self, data: bytes):
        """Returns ('start', None), ('end', pcm), ('drop', None) events."""
        self.pending += data
        events = []
        while len(self.pending) >= self.FRAME:
            fr = bytes(self.pending[:self.FRAME]); del self.pending[:self.FRAME]
            rms = S.pcm_rms(fr)
            db = 20 * math.log10(rms / 32768) if rms > 0 else -100
            if self.floor is None:
                self.floor = db
            snr = db - self.floor
            if not self.active:
                # track the room: quickly down, slowly (1 dB/s) up
                self.floor += (db - self.floor) * 0.3 if db < self.floor else 0.02
                self.pre.append(fr); self.pre = self.pre[-self.PRE_FRAMES:]
                self.above = self.above + 1 if snr > self.START_DB else 0
                if self.above >= self.START_FRAMES:
                    self.active = True
                    self.buf = bytearray(b"".join(self.pre))
                    self.voiced, self.silence, self.frames = self.above, 0, len(self.pre)
                    events.append(("start", None))
                continue
            self.buf += fr
            self.frames += 1
            if snr > self.START_DB:
                self.voiced += 1
            self.silence = self.silence + 1 if snr < self.END_DB else 0
            if self.silence >= self.END_FRAMES or self.frames >= self.MAX_FRAMES:
                pcm, voiced = bytes(self.buf), self.voiced
                self.reset()
                events.append(("end", pcm) if voiced >= self.MIN_VOICED else ("drop", None))
        return events


def main():
    stations = station_names()
    s = open_bridge()
    print(f"Bridge open on {PORT}. AI: {S.describe_provider()}")
    print("Hands-free: just talk to Atlas. (Holding BOOT still works.) Ctrl+C to quit.")
    print("Follow-up questions keep the conversation context.\n")
    loop = asyncio.new_event_loop()  # one loop for the whole run (httpx connection pool)
    parser, history, pcm, recording = Parser(), [], bytearray(), False
    vad = Vad()
    singer = SingingDetector()            # live: dance while you sing, before the AI even answers
    sing_buf = bytearray()
    dance_sent = 0.0
    dancing = False
    last_loud = 0.0
    loud_hist = deque(maxlen=50)          # last 1 s: which 20 ms frames were clearly audible

    def stop_dancing(why: str):
        # Stop right away (the board otherwise holds the dance for the rest of the 1.5 s) and
        # forget the classifier's last second of audio so stale music can't restart it.
        nonlocal dancing, dance_sent
        s.write(b"M:neutral:1\n")
        dancing, dance_sent = False, 0.0
        singer.reset()
        print(f"  dance stopped ({why})", flush=True)
    mute_until = time.time() + 1.0          # let the noise floor settle first
    last_audio = time.time()

    def run_turn(utterance: bytes):
        nonlocal mute_until, last_audio, dance_sent, dancing
        if dancing:                       # the turn mutes the mic -> can't follow the music
            s.write(b"M:neutral:1\n")
            dancing, dance_sent = False, 0.0
        try:
            loop.run_until_complete(handle(utterance, history, stations, s, parser))
        except Exception as e:  # keep the bridge alive on API errors
            print(f"  ERROR: {S.describe_error(e)}")
            send_state(s, "ERROR")
        # drop everything the mic heard meanwhile (incl. Atlas' own voice from the laptop)
        s.reset_input_buffer()
        parser.buf.clear()
        vad.reset()
        singer.reset()
        sing_buf.clear()
        mute_until = time.time() + 0.8
        last_audio = time.time()                # the turn itself isn't a board reset
        print("\n  ... listening (just talk)", flush=True)
    if "--selftest" in sys.argv:     # speak one sentence on the board, no button needed
        audio, rate = loop.run_until_complete(S.synthesize("Hallo, ich bin Atlas. Hello, I am Atlas."))
        t0 = time.time()
        ok = play_on_device(s, parser, audio, rate)
        dur = len(audio) / (rate * 2)
        print(f"selftest: {dur:.1f} s of audio streamed in {time.time() - t0:.1f} s, complete={ok}")
        s.close()
        return
    print("  ... listening (just talk)", flush=True)
    try:
        while True:
            for t, payload in parser.feed(s.read(4096)):
                if t == "A":
                    last_audio = time.time()
                    if recording:                       # BOOT held: push-to-talk
                        pcm += payload
                        continue
                    if time.time() < mute_until:
                        continue
                    sing_buf += payload
                    while len(sing_buf) >= Vad.FRAME:
                        fr = bytes(sing_buf[:Vad.FRAME]); del sing_buf[:Vad.FRAME]
                        now = time.time()
                        rms = S.pcm_rms(fr)
                        db = 20 * math.log10(rms / 32768) if rms > 0 else -100
                        loud = vad.floor is None or db > vad.floor + DANCE_LOUD_DB
                        if vad.floor is None or db > vad.floor + DANCE_KEEP_DB:
                            last_loud = now
                        loud_hist.append(loud)
                        loud_frac = sum(loud_hist) / len(loud_hist)
                        # room hiss can look like "Music" to YAMNet: only dance to real sound
                        if singer.feed(fr) >= 1.0 and loud_frac >= DANCE_LOUD_FRAC:
                            if not dancing:
                                print("  ♪ music / singing detected - dancing!", flush=True)
                                dancing = True
                            if now - dance_sent > 0.5:          # short holds, refreshed often
                                s.write(b"M:dancing:1500\n")
                                dance_sent = now
                        elif dancing and singer.misses >= 3:    # classifier: no music for 0.75 s
                            stop_dancing("no more music")
                        if dancing and now - last_loud > DANCE_QUIET_S:   # it went quiet
                            stop_dancing("silence")
                    for ev, utt in vad.feed(payload):
                        if ev == "start":
                            send_state(s, "LISTENING")
                            print("  hearing you ...", flush=True)
                        elif ev == "drop":
                            send_state(s, "IDLE")
                        elif ev == "end":
                            run_turn(utt)
                elif t == "S":                          # BOOT pressed
                    pcm, recording = bytearray(vad.buf), True
                    vad.reset()
                    print("  listening (BOOT) ...", flush=True)
                elif t == "E" and recording:            # BOOT released
                    recording = False
                    run_turn(bytes(pcm))
            # board reset / unplugged: no audio for 3 s -> put it back into bridge mode
            if time.time() - last_audio > 3:
                print("  board stopped streaming (reset?) - reconnecting ...", flush=True)
                while not handshake(s):
                    time.sleep(1)
                print("  reconnected", flush=True)
                vad.reset()
                last_audio = time.time()
                mute_until = time.time() + 1.0
    except KeyboardInterrupt:
        print("\nbye")
    finally:
        s.close()


if __name__ == "__main__":
    main()
