"""Temporary stand-in for the device: laptop mic + laptop speakers, same AI pipeline as the ESP32.

Press SPACE to start talking, SPACE again to stop. Q quits. Follow-ups keep the context.
    backend\\.venv\\Scripts\\python.exe backend\\laptop_voice.py
"""
import array
import asyncio
import math
import msvcrt
import os
import re
import sys
import time
import winsound

import sounddevice as sd

import server as S

sys.stdout.reconfigure(encoding="utf-8")
HERE = os.path.dirname(os.path.abspath(__file__))
RATE = S.MIC_RATE  # 16 kHz mono int16, same as the ESP32 sends


def station_names() -> list[str]:
    try:
        with open(os.path.join(HERE, "..", "include", "stations.h"), encoding="utf-8") as f:
            return re.findall(r'\{\s*"([^"]+)"\s*,\s*"', f.read())
    except OSError:
        return []


def resample(pcm: bytes, src: int, dst: int) -> bytes:
    """Linear-interpolation resampler for s16 mono (only used if the mic refuses 16 kHz)."""
    if src == dst:
        return pcm
    a = array.array("h"); a.frombytes(pcm)
    n = int(len(a) * dst / src)
    out = array.array("h", bytes(2 * n))
    for i in range(n):
        x = i * src / dst
        j = int(x); f = x - j
        b = a[j + 1] if j + 1 < len(a) else a[j]
        out[i] = int(a[j] * (1 - f) + b * f)
    return out.tobytes()


def wait_key() -> str:
    while True:
        k = msvcrt.getwch()
        if k in (" ", "q", "Q"):
            return k.lower()


def record() -> bytes:
    chunks: list[bytes] = []
    rate = RATE
    try:
        stream = sd.RawInputStream(samplerate=RATE, channels=1, dtype="int16",
                                   callback=lambda d, f, t, s: chunks.append(bytes(d)))
    except sd.PortAudioError:  # device can't do 16 kHz: record native, resample afterwards
        rate = int(sd.query_devices(kind="input")["default_samplerate"])
        stream = sd.RawInputStream(samplerate=rate, channels=1, dtype="int16",
                                   callback=lambda d, f, t, s: chunks.append(bytes(d)))
    with stream:
        winsound.Beep(1000, 80)
        print("  listening ... (SPACE to stop)", flush=True)
        t0 = time.time()
        while time.time() - t0 < 20:
            if msvcrt.kbhit() and msvcrt.getwch() == " ":
                break
            time.sleep(0.02)
    return resample(b"".join(chunks), rate, RATE)


async def turn(pcm: bytes, history: list, stations: list[str]):
    secs = len(pcm) / (RATE * 2)
    rms = S.pcm_rms(pcm)
    db = 20 * math.log10(rms / 32768) if rms > 0 else -120
    with open(os.path.join(HERE, "last_laptop_recording.wav"), "wb") as f:
        f.write(S.to_wav(pcm))
    print(f"  recorded {secs:.1f} s, level {db:.1f} dBFS")
    if secs < S.MIN_SECONDS or rms < S.SILENCE_RMS:
        print("  too short or too quiet")
        return
    t0 = time.monotonic()
    text, out, _ = await S.understand(pcm, history, S.system_prompt("assistant", "", stations, "60"))
    t1 = time.monotonic()
    print(f"  heard  : {text!r}")
    if not text:
        return
    reply = str(out.get("reply") or "").strip()
    print(f"  reply  : {reply!r}")
    print(f"  intent : {S.clean_intent(out.get('intent'), stations)}  lang {out.get('lang')}  ({t1 - t0:.1f} s)")
    history += [{"role": "user", "content": text}, {"role": "assistant", "content": reply}]
    del history[: -2 * S.HISTORY_TURNS]
    if reply:
        audio, rate = await S.synthesize(reply, str(out.get("lang") or ""))
        print(f"  speech : {len(audio) / (rate * 2):.1f} s ({time.monotonic() - t1:.1f} s), "
              f"total {time.monotonic() - t0:.1f} s")
        winsound.PlaySound(S.to_wav(audio, rate), winsound.SND_MEMORY)


def main():
    d = sd.query_devices(kind="input")
    print(f"Atlas on the laptop. Mic: {d['name']}. AI: {S.describe_provider()}")
    print("SPACE = start talking, SPACE = stop, Q = quit.\n")
    loop = asyncio.new_event_loop()
    history: list = []
    stations = station_names()
    while True:
        if wait_key() == "q":
            break
        pcm = record()
        try:
            loop.run_until_complete(turn(pcm, history, stations))
        except Exception as e:  # keep running on API errors
            print(f"  ERROR: {S.describe_error(e)}")
        print()


if __name__ == "__main__":
    import ctypes
    ctypes.windll.kernel32.SetConsoleTitleW("Atlas")
    try:
        main()
    except KeyboardInterrupt:
        pass
    except Exception as e:  # started from the desktop shortcut: keep the window open
        print(f"\nAtlas stopped with an error: {e}")
        input("Press Enter to close.")
