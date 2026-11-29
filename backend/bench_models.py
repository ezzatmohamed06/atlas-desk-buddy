"""Times each Gemini model on a saved recording (one call each, no retries).
    backend\\.venv\\Scripts\\python.exe backend\\bench_models.py [file.wav]
"""
import asyncio
import base64
import os
import sys
import time
import wave

import httpx

import server as S

sys.stdout.reconfigure(encoding="utf-8")
path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "last_laptop_recording.wav")
MODELS = ["gemini-3.8-flash", "gemini-3.7-flash", "gemini-3.6-flash", "gemini-3.5-flash",
          "gemini-3.5-flash-lite", "gemini-flash-latest", "gemini-flash-lite-latest", "gemini-2.5-flash"]


async def one(model, wav):
    user = [{"type": "text", "text": "Transcribe into \"transcript\" and respond as instructed."},
            {"type": "input_audio", "input_audio": {"data": base64.b64encode(wav).decode(), "format": "wav"}}]
    msgs = [{"role": "system", "content": S.system_prompt("assistant", "", [], "60")},
            {"role": "user", "content": user}]
    t0 = time.monotonic()
    try:
        out = await asyncio.wait_for(
            S.chat_json(f"{S.GEMINI['base']}/openai", S.GEMINI["key"], model, msgs), timeout=20)
        return f"{time.monotonic() - t0:5.1f} s  OK   heard {out.get('transcript')!r}"
    except asyncio.TimeoutError:
        return "  >20 s  TIMEOUT"
    except httpx.HTTPStatusError as e:
        return f"{time.monotonic() - t0:5.1f} s  HTTP {e.response.status_code}"
    except Exception as e:
        return f"{time.monotonic() - t0:5.1f} s  {type(e).__name__}"


async def main():
    with wave.open(path) as w:
        wav = S.to_wav(w.readframes(w.getnframes()))
    for m in MODELS:
        print(f"{m:26s}", await one(m, wav), flush=True)


asyncio.run(main())
