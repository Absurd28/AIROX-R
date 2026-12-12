#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Make the synthetic user's recordings: Kokoro speaks each line into a WAV file.

  say_wav.py [--voice am_michael] OUT.wav "text" [OUT2.wav "text" ...]

The voice is not AIRA-R's (af_heart), so AIRA-R never hears itself. An empty text writes a
second of silence (a recording where nobody spoke). Uses airar.tts's speech worker, so it needs
AIROXR_TTS_PYTHON (a Python with requirements-voice.txt) and AIROXR_VOICE_MODELS.
"""
from __future__ import annotations

import argparse
import sys
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "assistant"))
from airar.tts import Speaker  # noqa: E402


def silence(path: Path, seconds: float = 1.0, rate: int = 16000) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"\0\0" * int(seconds * rate))


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--voice", default="am_michael")
    p.add_argument("pairs", nargs="+", help="OUT.wav TEXT ...")
    args = p.parse_args()
    if len(args.pairs) % 2:
        p.error("give OUT.wav TEXT pairs")
    s = Speaker(voice=args.voice, play=False)
    try:
        for out, text in zip(args.pairs[::2], args.pairs[1::2]):
            path = Path(out)
            if not text.strip():
                silence(path)
                print(f"{path}: (silence)")
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            seconds = s.synth(text, path)
            print(f"{path}: {seconds:.2f} s: {text}")
    finally:
        s.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
