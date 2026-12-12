#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRA's aira/tts_worker.py (AIRUX, MIT, Copyright (c) 2026 Aryan Mitra; see NOTICE).
"""Kokoro speech synthesis in its own process: python3 -I tts_worker.py

Kokoro's phonemes come from eSpeak NG and phonemizer, which are GPL-3.0. They load only here, in
a separate program started by airar.tts, never in AIRA-R's own process. This file imports nothing
from AIRA-R, so it can run on any Python that has kokoro-onnx (requirements-voice.txt).

Protocol: one JSON object per line on stdin {"text", "voice", "path", "speed"}; one JSON line back
{"ok": true, "seconds": x} or {"ok": false, "error": "..."}. The first line out is
{"ok": true, "ready": true, "voices": [...]} once the model is loaded.
Models: $AIROXR_VOICE_MODELS/kokoro-v1.0.onnx and voices-v1.0.bin.
"""
from __future__ import annotations

import json
import os
import sys
import wave
from pathlib import Path

MODELS = Path(os.environ.get("AIROXR_VOICE_MODELS", Path.home() / ".cache" / "airoxr-voice-models"))


def main() -> int:
    out = sys.stdout
    try:
        import numpy as np
        from kokoro_onnx import Kokoro
        k = Kokoro(str(MODELS / "kokoro-v1.0.onnx"), str(MODELS / "voices-v1.0.bin"))
    except Exception as exc:  # report and stop: the speaker says so plainly
        out.write(json.dumps({"ok": False, "error": f"{type(exc).__name__}: {exc}"}) + "\n")
        out.flush()
        return 1
    out.write(json.dumps({"ok": True, "ready": True, "voices": sorted(k.get_voices())}) + "\n")
    out.flush()
    for line in sys.stdin:
        try:
            req = json.loads(line)
            samples, sr = k.create(req["text"], voice=req.get("voice", "af_heart"),
                                   speed=float(req.get("speed", 1.0)), lang="en-us")
            pcm = (np.clip(samples, -1, 1) * 32767).astype("<i2")
            path = Path(req["path"])
            path.parent.mkdir(parents=True, exist_ok=True)
            with wave.open(str(path), "wb") as w:
                w.setnchannels(1)
                w.setsampwidth(2)
                w.setframerate(sr)
                w.writeframes(pcm.tobytes())
            reply = {"ok": True, "seconds": round(len(samples) / sr, 3)}
        except Exception as exc:  # report, keep serving
            reply = {"ok": False, "error": f"{type(exc).__name__}: {exc}"}
        out.write(json.dumps(reply) + "\n")
        out.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
