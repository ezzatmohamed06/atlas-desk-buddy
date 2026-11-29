"""Live singing detector: Google's YAMNet sound classifier (AudioSet, 521 classes) on the laptop.

Replaces the earlier hand-tuned pitch rules, which could not separate real singing from
monotone speech on real recordings (2026-11-28). YAMNet was trained on millions of labelled
clips and has "Singing", "Humming", "Song", "Vocal music" ... next to "Speech".

Model: backend/models/yamnet.tflite (MediaPipe float32 v1, 4.0 MB, labels embedded),
runtime: ai-edge-litert 2.4.1. Input 0.975 s @ 16 kHz, evaluated every HOP samples.

    python backend/singing.py file.wav [-v]   -> when it would dance (+ scores with -v)
"""
import os
import sys
import zipfile

import numpy as np
from ai_edge_litert.interpreter import Interpreter

RATE = 16000
WIN = 15600                      # 0.975 s, YAMNet's input
HOP = 4000                       # evaluate every 0.25 s
MODEL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "models", "yamnet.tflite")

# On the board mic (300 Hz high-pass, small room) real singing shows up as a mix of "Speech" with
# Chant / Mantra / Humming / Singing / Music, while real speech is Speech 0.74-0.99 and ~0 for these.
SING_LABELS = {"Singing", "Choir", "Child singing", "Synthetic singing", "Humming", "Yodeling",
               "Chant", "Mantra", "Vocal music", "Song", "Rapping", "A capella", "Music",
               "Lullaby", "Beatboxing"}
SPEECH_LABELS = {"Speech", "Child speech, kid speaking", "Conversation", "Narration, monologue",
                 "Speech synthesizer"}   # Atlas' own TTS voice must not count as music
SING_MIN = 0.30                  # strongest music/singing-type class must reach this ...
SING_OVER_SPEECH = 1.0           # ... and beat the Speech score (TTS speech: Music 0.59 vs Speech 0.85)
                                 # (real speech: singing-type classes ~0.00 -> ratio ~0)
HITS_NEEDED = 3                  # consecutive positive evaluations (0.25 s apart)


class SingingDetector:
    def __init__(self):
        self.it = Interpreter(model_path=MODEL)
        self.it.allocate_tensors()
        self.inp = self.it.get_input_details()[0]["index"]
        self.out = self.it.get_output_details()[0]["index"]
        labels = zipfile.ZipFile(MODEL).read("yamnet_label_list.txt").decode().splitlines()
        self.sing_idx = [i for i, l in enumerate(labels) if l in SING_LABELS]
        self.speech_idx = [i for i, l in enumerate(labels) if l in SPEECH_LABELS]
        self.labels = labels
        self.reset()

    def reset(self):
        self.buf = np.zeros(0, dtype=np.float32)
        self.since = 0
        self.hits = 0
        self.misses = 0                  # consecutive negative evaluations
        self.last = (0.0, 0.0)

    def classify(self, x: np.ndarray):
        self.it.set_tensor(self.inp, x.astype(np.float32))
        self.it.invoke()
        s = self.it.get_tensor(self.out)[0]
        return float(s[self.sing_idx].max()), float(s[self.speech_idx].max()), s

    def feed(self, frame_bytes: bytes) -> float:
        """Feed any amount of s16le 16 kHz audio. Returns >= 1.0 while singing, else < 1."""
        x = np.frombuffer(frame_bytes, dtype="<i2").astype(np.float32) / 32768.0
        self.buf = np.concatenate([self.buf, x])[-WIN:]
        self.since += len(x)
        if len(self.buf) < WIN or self.since < HOP:
            return 1.0 if self.hits >= HITS_NEEDED else 0.0
        self.since = 0
        sing, speech, _ = self.classify(self.buf)
        self.last = (sing, speech)
        positive = sing >= SING_MIN and sing > speech * SING_OVER_SPEECH
        self.hits = self.hits + 1 if positive else 0
        self.misses = 0 if positive else self.misses + 1
        return 1.0 + sing if self.hits >= HITS_NEEDED else min(0.99, sing / SING_MIN * 0.5)


if __name__ == "__main__":
    import wave
    with wave.open(sys.argv[1]) as w:
        data = w.readframes(w.getnframes())
    d = SingingDetector()
    first = None
    verbose = "-v" in sys.argv
    for i in range(0, len(data), HOP * 2):
        sc = d.feed(data[i:i + HOP * 2])
        t = (i + HOP * 2) / 2 / RATE
        if verbose and d.since == 0 and len(d.buf) == WIN:
            print(f"  {t:4.2f}s sing {d.last[0]:.2f} speech {d.last[1]:.2f} {'DANCE' if sc >= 1 else ''}")
        if sc >= 1 and first is None:
            first = t
    print("would dance after %.2f s" % first if first is not None else "no dance")
