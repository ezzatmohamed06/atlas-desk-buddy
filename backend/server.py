"""Atlas backend: ESP32 mic audio -> understanding (transcript + reply + intent) -> TTS (raw PCM).

Runs on the laptop (later a Raspberry Pi). API keys live only here, in backend/.env.

Providers (AI_PROVIDER in .env, default: gemini if GEMINI_API_KEY is set, else openai):
  gemini  one multimodal chat call (audio in -> JSON with transcript/reply/intent) via Gemini's
          OpenAI-compatible endpoint, TTS via Gemini's native generateContent speech API.
          Free tier: Google may use the content to improve its products.
  openai  STT -> chat -> TTS, each stage any OpenAI-compatible API (own base URL/key/model).

Protocol with the ESP32: see src/assistant.h. serial_bridge.py reuses understand()/synthesize().
"""
import array
import asyncio
import base64
import io
import json
import logging
import math
import os
import re
import secrets
import time
import wave
from collections import OrderedDict

import httpx
from dotenv import load_dotenv
from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import JSONResponse, StreamingResponse

load_dotenv(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".env"))


def env(name, default=None):
    v = os.getenv(name)
    return v.strip() if v not in (None, "") else default


TOKEN = env("ATLAS_TOKEN")
GEMINI = {"key": env("GEMINI_API_KEY"),
          "base": "https://generativelanguage.googleapis.com/v1beta",
          # 2026-11-28 benchmark on a real recording: 3.5-flash-lite 1.3 s, flash-lite-latest 1.1 s,
          # 3.5-flash 19.8 s, 3.8-flash 503, 3.6/3.7-flash >20 s. Lite models are plenty for this job.
          "model": env("GEMINI_MODEL", "gemini-3.5-flash-lite"),
          "tts_model": env("GEMINI_TTS_MODEL", "gemini-3.8-flash-tts"),
          "voice": env("GEMINI_VOICE", "Kore"),
          # tried in order when a model is overloaded (503) or rate-limited (429)
          "fallback": [m.strip() for m in env("GEMINI_FALLBACK_MODELS",
                                              "gemini-flash-lite-latest,gemini-3.5-flash").split(",")
                       if m.strip()],
          "tts_fallback": [m.strip() for m in env("GEMINI_TTS_FALLBACK_MODELS",
                                                  "gemini-3.8-flash-lite-tts,gemini-3.1-flash-tts-preview").split(",")
                           if m.strip()]}
PROVIDER = env("AI_PROVIDER", "gemini" if GEMINI["key"] else "openai").lower()

_key = env("OPENAI_API_KEY")
STT = {"base": env("STT_BASE_URL", "https://api.openai.com/v1"), "key": env("STT_API_KEY", _key),
       "model": env("STT_MODEL", "gpt-4o-mini-transcribe")}
LLM = {"base": env("LLM_BASE_URL", "https://api.openai.com/v1"), "key": env("LLM_API_KEY", _key),
       "model": env("LLM_MODEL", "gpt-4o-mini")}
TTS = {"base": env("TTS_BASE_URL", "https://api.openai.com/v1"), "key": env("TTS_API_KEY", _key),
       "model": env("TTS_MODEL", "gpt-4o-mini-tts"), "voice": env("TTS_VOICE", "alloy")}
OPENAI_TTS_RATE = int(env("TTS_RATE", "24000"))  # OpenAI response_format=pcm: 24 kHz s16le mono

MIC_RATE = 16000
MAX_AUDIO_BYTES = MIC_RATE * 2 * 20  # 20 s hard limit
MIN_SECONDS = 0.3
SILENCE_RMS = 60  # int16 RMS below this = nobody spoke
HISTORY_TURNS = 8
SESSION_TTL = 300

# must match exprFromName() in src/ui_anim.cpp
EMOTIONS = ["neutral", "happy", "laughing", "love", "excited", "surprised", "confused", "thinking",
            "sad", "angry", "sleepy", "dancing"]


def clean_emotion(e) -> str:
    e = str(e or "").strip().lower()
    return e if e in EMOTIONS else "happy"


INTENTS = {"none", "radio_play", "radio_stop", "radio_next", "radio_prev", "radio_station",
           "volume_up", "volume_down", "volume_set", "assistant_mode"}

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("atlas")
logging.getLogger("httpx").setLevel(logging.WARNING)

if not TOKEN:
    raise SystemExit("ATLAS_TOKEN missing in backend/.env (must match BACKEND_TOKEN in include/secrets.h)")
if PROVIDER == "gemini":
    if not GEMINI["key"]:
        raise SystemExit("AI_PROVIDER=gemini but GEMINI_API_KEY is empty in backend/.env")
elif PROVIDER == "openai":
    if not all(s["key"] for s in (STT, LLM, TTS)):
        raise SystemExit("API key missing in backend/.env (OPENAI_API_KEY or the per-stage *_API_KEY)")
else:
    raise SystemExit(f"unknown AI_PROVIDER {PROVIDER!r} (gemini or openai)")

http = httpx.AsyncClient(timeout=httpx.Timeout(45.0, connect=5.0))


# ------------------------------------------------------------------ audio helpers
def pcm_rms(pcm: bytes) -> float:
    a = array.array("h")
    a.frombytes(pcm[: len(pcm) // 2 * 2])
    if not a:
        return 0.0
    return math.sqrt(sum(x * x for x in a) / len(a))


def to_wav(pcm: bytes, rate: int = MIC_RATE) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return buf.getvalue()


def parse_json_reply(content: str) -> dict:
    """LLMs sometimes wrap JSON in ``` fences or add text; take the outermost {...}."""
    try:
        return json.loads(content)
    except (json.JSONDecodeError, TypeError):
        pass
    m = re.search(r"\{.*\}", content or "", re.S)
    if m:
        try:
            return json.loads(m.group(0))
        except json.JSONDecodeError:
            pass
    return {"reply": (content or "").strip(), "lang": "", "intent": {"type": "none"}}


def describe_error(e: Exception) -> str:
    if isinstance(e, httpx.HTTPStatusError):
        body = e.response.text[:400].replace("\n", " ")
        return f"HTTP {e.response.status_code} from {e.request.url.host}: {body}"
    return f"{type(e).__name__}: {e}"


# ------------------------------------------------------------------ prompt / intents
def system_prompt(mode: str, station: str, stations: list[str], volume: str) -> str:
    return f"""You are Atlas, a friendly voice assistant living in a small desk device with a speaker.
The user speaks English, German or Arabic. Always answer in the language the user used.
Your reply is converted to speech: keep it short (1-3 sentences), conversational, no markdown,
no lists, no emojis, no URLs.

The device also has an internet radio.
Current mode: {mode}. Current station: {station or "none"}. Volume: {volume}/100.
Available stations: {", ".join(stations) if stations else "none configured"}.

Respond ONLY with a JSON object:
{{"transcript": "<exactly what the user said>", "reply": "<what to say>", "lang": "en|de|ar", "emotion": "<emotion>", "intent": {{"type": "<type>", "station": "<name or empty>", "value": <integer or 0>}}}}

"emotion" is the facial expression your little pixel body shows while you answer, reacting to
what the user said: one of {", ".join(EMOTIONS)}. Pick what a warm, playful companion would feel
(a compliment -> love, a joke -> laughing, bad news -> sad, an insult -> angry, a puzzling
question -> confused, a hard question -> thinking, good news -> excited).
If the user SINGS, hums, raps or plays music to you (listen to the audio itself, not just the
words), use "dancing" and reply in a playful way, e.g. cheer, sing a line back or ask for more.

Intent types:
- none: normal conversation or question
- radio_play: play/resume the radio ("play the radio", "Radio an", "شغل الراديو")
- radio_stop: stop/pause the radio
- radio_next / radio_prev: next / previous station
- radio_station: play a specific station; "station" MUST be copied exactly from the list above
- volume_up / volume_down: louder / quieter
- volume_set: set volume, "value" 0-100
- assistant_mode: switch to assistant mode (stops the radio)
For commands, the reply is a very short confirmation, e.g. "Playing SWR3." or "Okay."
If a requested station is not in the list, use type none and say so briefly.
If the audio contains no understandable speech, return an empty transcript and empty reply."""


def clean_intent(raw, stations: list[str]) -> dict:
    raw = raw if isinstance(raw, dict) else {}
    t = raw.get("type") if raw.get("type") in INTENTS else "none"
    station = str(raw.get("station") or "")
    if t == "radio_station":
        match = next((s for s in stations if s.lower() == station.lower()), None)
        if not match:
            t, station = "none", ""
        else:
            station = match
    try:
        value = max(0, min(100, int(raw.get("value") or 0)))
    except (TypeError, ValueError):
        value = 0
    return {"type": t, "station": station, "value": value}


# ------------------------------------------------------------------ OpenAI-style pipeline
async def speech_to_text(wav: bytes) -> str:
    r = await http.post(f"{STT['base']}/audio/transcriptions",
                        headers={"Authorization": f"Bearer {STT['key']}"},
                        files={"file": ("speech.wav", wav, "audio/wav")},
                        data={"model": STT["model"]})
    r.raise_for_status()
    return (r.json().get("text") or "").strip()


async def chat_json(base: str, key: str, model: str, messages: list) -> dict:
    body = {"model": model, "messages": messages, "temperature": 0.6,
            "response_format": {"type": "json_object"}}
    r = await http.post(f"{base}/chat/completions", headers={"Authorization": f"Bearer {key}"}, json=body)
    if r.status_code == 400 and "response_format" in r.text:   # provider without JSON mode
        body.pop("response_format")
        r = await http.post(f"{base}/chat/completions", headers={"Authorization": f"Bearer {key}"}, json=body)
    r.raise_for_status()
    return parse_json_reply(r.json()["choices"][0]["message"]["content"])


RETRY_STATUS = {429, 500, 503}
ATTEMPT_TIMEOUT = float(env("AI_ATTEMPT_TIMEOUT", "10"))  # a model slower than this is skipped


exhausted_until: dict[str, float] = {}   # model -> time.time() when its daily quota resets


class QuotaExhausted(httpx.HTTPError):
    pass


def _daily_quota_reset(e: httpx.HTTPStatusError) -> float | None:
    """If a 429 is a per-DAY quota, return seconds until reset (Google's retryDelay)."""
    try:
        err = e.response.json()["error"]
    except Exception:
        return None
    details = err.get("details", [])
    per_day = any("PerDay" in v.get("quotaId", "") for d in details for v in d.get("violations", []))
    if not per_day:
        return None
    for d in details:
        if "retryDelay" in d:
            try:
                return float(str(d["retryDelay"]).rstrip("s"))
            except ValueError:
                pass
    return 3600.0


async def with_fallback(models: list[str], call):
    """call(model) -> awaitable. Busy model: retry once after 1 s, then the next model.
    A model that takes longer than ATTEMPT_TIMEOUT is skipped straight away.
    A model whose DAILY free quota is used up is skipped until Google says it resets."""
    last = None
    live = [m for m in models if exhausted_until.get(m, 0) <= time.time()]
    if not live:
        raise QuotaExhausted("daily quota used up for: " + ", ".join(models))
    for m in live:
        for attempt in range(2):
            try:
                return await asyncio.wait_for(call(m), timeout=ATTEMPT_TIMEOUT)
            except asyncio.TimeoutError as e:
                log.warning("%s slower than %.0f s - trying next model", m, ATTEMPT_TIMEOUT)
                last = e
                break
            except httpx.HTTPStatusError as e:
                if e.response.status_code not in RETRY_STATUS:
                    raise
                last = e
                reset = _daily_quota_reset(e) if e.response.status_code == 429 else None
                if reset:
                    exhausted_until[m] = time.time() + reset
                    log.warning("%s: daily free quota used up - skipping it for %.1f h", m, reset / 3600)
                    break
                log.warning("%s busy (HTTP %s) - %s", m, e.response.status_code,
                            "retrying" if attempt == 0 else "trying next model")
                if attempt == 0:
                    await asyncio.sleep(1.0)
    if isinstance(last, asyncio.TimeoutError):
        raise httpx.ReadTimeout(f"all models slower than {ATTEMPT_TIMEOUT:.0f} s: {', '.join(models)}")
    if all(exhausted_until.get(m, 0) > time.time() for m in models):
        raise QuotaExhausted("daily quota used up for: " + ", ".join(models))
    raise last


# ------------------------------------------------------------------ public pipeline
async def understand(pcm: bytes, history: list, prompt: str) -> tuple[str, dict, dict]:
    """Audio -> (transcript, llm_json, timings)."""
    wav = to_wav(pcm)
    t0 = time.monotonic()
    if PROVIDER == "gemini":
        user = [{"type": "text", "text": "Here is what the user said (audio). Transcribe it into "
                                         "\"transcript\" and respond as instructed."},
                {"type": "input_audio",
                 "input_audio": {"data": base64.b64encode(wav).decode(), "format": "wav"}}]
        msgs = [{"role": "system", "content": prompt}, *history, {"role": "user", "content": user}]
        out = await with_fallback([GEMINI["model"], *GEMINI["fallback"]],
                                  lambda m: chat_json(f"{GEMINI['base']}/openai", GEMINI["key"], m, msgs))
        text = str(out.get("transcript") or "").strip()
        return text, out, {"understand": time.monotonic() - t0}
    text = await speech_to_text(wav)
    t1 = time.monotonic()
    if not text:
        return "", {}, {"stt": t1 - t0}
    out = await chat_json(LLM["base"], LLM["key"], LLM["model"],
                          [{"role": "system", "content": prompt}, *history,
                           {"role": "user", "content": text}])
    return text, out, {"stt": t1 - t0, "llm": time.monotonic() - t1}


def _rate_from_mime(mime: str, default: int = 24000) -> int:
    m = re.search(r"rate=(\d+)", mime or "")
    return int(m.group(1)) if m else default


def _windows_tts(text: str, lang: str) -> tuple[bytes, int]:
    """Offline fallback: an installed Windows voice for `lang`. Returns (b"", 24000) if none."""
    import subprocess
    import tempfile
    lang = (lang or "en").lower()[:2]
    fd, out = tempfile.mkstemp(suffix=".wav")
    os.close(fd)
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            os.path.join(os.path.dirname(os.path.abspath(__file__)), "windows_tts.ps1"),
                            lang, out],
                           input=text.encode("utf-8"), capture_output=True, timeout=30)
        if r.returncode == 3:
            log.warning("no Windows voice installed for '%s' - reply is text only", lang)
            return b"", 24000
        if r.returncode != 0:
            log.error("Windows TTS failed: %s", r.stderr.decode(errors="replace")[:300])
            return b"", 24000
        with wave.open(out) as w:
            return w.readframes(w.getnframes()), w.getframerate()
    finally:
        try:
            os.remove(out)
        except OSError:
            pass


async def synthesize(text: str, lang: str = "") -> tuple[bytes, int]:
    """Text -> (s16le mono PCM, sample rate). Gemini voice while its (10/day free) quota lasts,
    then the offline Windows voice for the reply's language."""
    if PROVIDER == "gemini":
        try:
            return await _gemini_tts(text)
        except (QuotaExhausted, httpx.HTTPError, KeyError, IndexError) as e:
            if not isinstance(e, QuotaExhausted):
                log.warning("Gemini TTS failed (%s) - using the Windows voice", describe_error(e))
            return await asyncio.to_thread(_windows_tts, text, lang)
    r = await http.post(f"{TTS['base']}/audio/speech",
                        headers={"Authorization": f"Bearer {TTS['key']}"},
                        json={"model": TTS["model"], "voice": TTS["voice"], "input": text,
                              "response_format": "pcm"})
    r.raise_for_status()
    return r.content, OPENAI_TTS_RATE


async def _gemini_tts(text: str) -> tuple[bytes, int]:
    """Gemini TTS with model fallback; raises QuotaExhausted when every TTS model is used up."""
    async def call(model):
        r = await http.post(
            f"{GEMINI['base']}/models/{model}:generateContent",
            headers={"x-goog-api-key": GEMINI["key"]},
            json={"contents": [{"parts": [{"text": text}]}],
                  "generationConfig": {"responseModalities": ["AUDIO"],
                                       "speechConfig": {"voiceConfig": {"prebuiltVoiceConfig":
                                                                        {"voiceName": GEMINI["voice"]}}}}})
        r.raise_for_status()
        return r
    r = await with_fallback([GEMINI["tts_model"], *GEMINI["tts_fallback"]], call)
    part = r.json()["candidates"][0]["content"]["parts"][0]["inlineData"]
    audio = base64.b64decode(part["data"])
    if audio[:4] == b"RIFF":                       # WAV container -> raw PCM
        with wave.open(io.BytesIO(audio)) as w:
            return w.readframes(w.getnframes()), w.getframerate()
    return audio, _rate_from_mime(part.get("mimeType", ""))


def describe_provider() -> str:
    if PROVIDER == "gemini":
        return f"gemini: {GEMINI['model']} (audio->reply) | TTS {GEMINI['tts_model']} voice {GEMINI['voice']}"
    return f"openai-style: STT {STT['model']} | LLM {LLM['model']} | TTS {TTS['model']}"


# ------------------------------------------------------------------ HTTP API for the ESP32
app = FastAPI(title="Atlas backend")
sessions: dict[str, dict] = {}
pending_audio: "OrderedDict[str, dict]" = OrderedDict()

EMPTY = {"transcript": "", "reply": "", "lang": "", "intent": {"type": "none", "station": "", "value": 0},
         "audio": "", "audio_rate": 24000}


def check_token(request: Request):
    if not secrets.compare_digest(request.headers.get("x-atlas-token", ""), TOKEN):
        raise HTTPException(status_code=401, detail="bad token")


def get_session(sid: str) -> dict:
    now = time.time()
    for k in [k for k, v in sessions.items() if now - v["t"] > SESSION_TTL]:
        del sessions[k]
    s = sessions.setdefault(sid, {"t": now, "history": []})
    s["t"] = now
    return s


@app.get("/health")
async def health():
    return {"ok": True, "provider": describe_provider()}


@app.post("/turn")
async def turn(request: Request):
    check_token(request)
    pcm = bytearray()
    async for chunk in request.stream():
        pcm += chunk
        if len(pcm) > MAX_AUDIO_BYTES:
            break
    h = request.headers
    sid = h.get("x-atlas-session", "default")
    stations = [s for s in h.get("x-atlas-stations", "").split("|") if s]
    seconds = len(pcm) / (MIC_RATE * 2)
    rms = pcm_rms(bytes(pcm))
    log.info("turn %s: %.1f s audio, rms %.0f, mode %s", sid, seconds, rms, h.get("x-atlas-mode"))
    if seconds < MIN_SECONDS or rms < SILENCE_RMS:
        return JSONResponse(EMPTY)

    session = get_session(sid)
    prompt = system_prompt(h.get("x-atlas-mode", "assistant"), h.get("x-atlas-station", ""),
                           stations, h.get("x-atlas-volume", "?"))
    try:
        text, out, timings = await understand(bytes(pcm), session["history"], prompt)
    except (httpx.HTTPError, KeyError, IndexError) as e:
        log.error("AI service error: %s", describe_error(e))
        raise HTTPException(status_code=502, detail="AI service error")
    if not text:
        return JSONResponse(EMPTY)

    reply = str(out.get("reply") or "").strip()
    intent = clean_intent(out.get("intent"), stations)
    session["history"] += [{"role": "user", "content": text}, {"role": "assistant", "content": reply}]
    session["history"] = session["history"][-2 * HISTORY_TURNS:]

    audio = ""
    if reply:
        aid = secrets.token_urlsafe(8)
        pending_audio[aid] = {"text": reply, "lang": str(out.get("lang") or ""), "t": time.time()}
        while len(pending_audio) > 20:
            pending_audio.popitem(last=False)
        audio = f"/audio/{aid}"

    log.info("heard %r -> %r intent=%s %s", text, reply, intent, timings)
    return JSONResponse({"transcript": text, "reply": reply, "lang": out.get("lang", ""),
                         "emotion": clean_emotion(out.get("emotion")),
                         "intent": intent, "audio": audio, "audio_rate": 24000})


@app.get("/audio/{aid}")
async def audio(aid: str, request: Request):
    check_token(request)
    item = pending_audio.pop(aid, None)
    if not item:
        raise HTTPException(status_code=404, detail="unknown audio id")

    if PROVIDER == "gemini":           # not streamed: the sample rate is known only afterwards
        try:
            pcm, rate = await synthesize(item["text"], item.get("lang", ""))
        except (httpx.HTTPError, KeyError, IndexError) as e:
            log.error("TTS error: %s", describe_error(e))
            raise HTTPException(status_code=502, detail="TTS error")

        async def once():
            for i in range(0, len(pcm), 4096):
                yield pcm[i:i + 4096]
        return StreamingResponse(once(), media_type="application/octet-stream",
                                 headers={"X-Audio-Rate": str(rate)})

    async def stream():
        async with http.stream("POST", f"{TTS['base']}/audio/speech",
                               headers={"Authorization": f"Bearer {TTS['key']}"},
                               json={"model": TTS["model"], "voice": TTS["voice"], "input": item["text"],
                                     "response_format": "pcm"}) as r:
            if r.status_code != 200:
                log.error("TTS error %s: %s", r.status_code, (await r.aread())[:300])
                return
            async for chunk in r.aiter_bytes(4096):
                yield chunk

    return StreamingResponse(stream(), media_type="application/octet-stream",
                             headers={"X-Audio-Rate": str(OPENAI_TTS_RATE)})
