"""Re-runs the AI pipeline on a saved recording (default: backend/last_laptop_recording.wav).
Shows every retry / fallback and the full error text. Plays the reply on the laptop.
    backend\\.venv\\Scripts\\python.exe backend\\replay_test.py [file.wav]
"""
import asyncio
import os
import sys
import time
import wave
import winsound

import server as S

sys.stdout.reconfigure(encoding="utf-8")
path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "last_laptop_recording.wav")


async def main():
    with wave.open(path) as w:
        pcm = w.readframes(w.getnframes())
    print(f"{path}: {len(pcm) / 32000:.1f} s | {S.describe_provider()}")
    t0 = time.monotonic()
    try:
        text, out, _ = await S.understand(pcm, [], S.system_prompt("assistant", "", [], "60"))
        print(f"understand OK ({time.monotonic() - t0:.1f} s): heard {text!r} -> {out}")
    except Exception as e:
        print("understand FAILED:", S.describe_error(e))
        return
    reply = str(out.get("reply") or "")
    if not reply:
        return
    t1 = time.monotonic()
    try:
        audio, rate = await S.synthesize(reply, str(out.get("lang") or ""))
        print(f"tts OK ({time.monotonic() - t1:.1f} s): {len(audio) / (rate * 2):.1f} s at {rate} Hz")
        winsound.PlaySound(S.to_wav(audio, rate), winsound.SND_MEMORY)
    except Exception as e:
        print("tts FAILED:", S.describe_error(e))


asyncio.run(main())
