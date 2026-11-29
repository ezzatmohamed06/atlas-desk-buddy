"""Checks the AI provider configured in backend/.env without the ESP32.

Lists which Gemini models the key can use, then runs one text turn and one TTS call
(the reply is played on the laptop speakers). Never prints the key.

    backend\\.venv\\Scripts\\python.exe backend\\check_ai.py
"""
import asyncio
import sys
import winsound

import httpx

import server as S

sys.stdout.reconfigure(encoding="utf-8")


async def main():
    import os
    for name in ("GEMINI_API_KEY", "OPENAI_API_KEY", "AI_PROVIDER"):
        v = os.getenv(name)
        print(f"  .env {name}: {'set (' + str(len(v.strip())) + ' chars)' if v and v.strip() else 'empty / missing'}")
    print("provider:", S.describe_provider())
    if S.PROVIDER != "gemini" and os.getenv("OPENAI_API_KEY", "").strip().startswith(("AQ.", "AIza")):
        print("The key on OPENAI_API_KEY looks like a Google key - rename that line to GEMINI_API_KEY.")
        return
    if S.PROVIDER == "gemini":
        r = await S.http.get(f"{S.GEMINI['base']}/models", headers={"x-goog-api-key": S.GEMINI["key"]},
                             params={"pageSize": 1000})
        if r.status_code != 200:
            print(f"model list failed: HTTP {r.status_code}: {r.text[:300]}")
            return
        names = sorted(m["name"].removeprefix("models/") for m in r.json().get("models", []))
        flash = [n for n in names if "flash" in n and "tts" not in n]
        tts = [n for n in names if "tts" in n]
        print(f"key OK - {len(names)} models available")
        print("  chat/audio (flash):", ", ".join(flash) or "none")
        print("  tts:", ", ".join(tts) or "none")
        for need in (S.GEMINI["model"], S.GEMINI["tts_model"]):
            print(f"  configured {need}: {'available' if need in names else 'NOT AVAILABLE - set it in .env'}")

    # one text-only turn through the same JSON prompt
    prompt = S.system_prompt("assistant", "", ["SWR3", "Deutschlandfunk"], "60")
    msgs = [{"role": "system", "content": prompt},
            {"role": "user", "content": "Hallo Atlas, spiel bitte SWR3."}]
    try:
        if S.PROVIDER == "gemini":
            out = await S.chat_json(f"{S.GEMINI['base']}/openai", S.GEMINI["key"], S.GEMINI["model"], msgs)
        else:
            out = await S.chat_json(S.LLM["base"], S.LLM["key"], S.LLM["model"], msgs)
        print("chat OK:", out)
    except httpx.HTTPError as e:
        print("chat FAILED:", S.describe_error(e))
        return
    try:
        pcm, rate = await S.synthesize(str(out.get("reply") or "Hallo, ich bin Atlas."))
        print(f"tts OK: {len(pcm) / (rate * 2):.1f} s of audio at {rate} Hz - playing on the laptop")
        winsound.PlaySound(S.to_wav(pcm, rate), winsound.SND_MEMORY)
    except (httpx.HTTPError, KeyError, IndexError) as e:
        print("tts FAILED:", S.describe_error(e))


asyncio.run(main())
