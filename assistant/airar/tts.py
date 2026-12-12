# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRA's aira/tts.py (AIRUX, MIT, Copyright (c) 2026 Aryan Mitra; see NOTICE).
"""AIRA-R's voice: Kokoro-82M (ONNX), voice af_heart, played with paplay.

Synthesis runs in a separate process (tts_worker.py), started once and kept alive, so the GPL-3.0
phoneme libraries Kokoro uses never load into AIRA-R. AIROXR_TTS_PYTHON picks the Python that runs
it (one with kokoro-onnx installed); the default is this one. Each utterance is written as a WAV
file so a test can check it, and playback can be turned off (play=False).
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

DEFAULT_VOICE = "af_heart"
WORKER = Path(__file__).resolve().with_name("tts_worker.py")


class Speaker:
    def __init__(self, voice: str = DEFAULT_VOICE, out_dir: Path | None = None, play: bool = True,
                 python: str | None = None):
        self.voice = voice
        self.out_dir = out_dir or Path(tempfile.gettempdir()) / "airoxr-speech"
        self.play = play
        self.python = python or os.environ.get("AIROXR_TTS_PYTHON") or sys.executable
        self._worker: subprocess.Popen | None = None
        self._lock = threading.Lock()
        self._n = 0

    def _engine(self) -> subprocess.Popen:
        """The speech worker (started on first use, restarted if it died)."""
        if self._worker is None or self._worker.poll() is not None:
            self._worker = subprocess.Popen([self.python, "-I", str(WORKER)], stdin=subprocess.PIPE,
                                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                                            env=os.environ.copy(), bufsize=1)
            ready = json.loads(self._worker.stdout.readline() or '{"ok": false, "error": "no answer"}')
            if not ready.get("ok"):
                self._worker = None
                raise RuntimeError(f"the speech worker did not start: {ready.get('error')}")
        return self._worker

    def synth(self, text: str, path: Path) -> float:
        """Write speech for text to a WAV file; returns its length in seconds."""
        w = self._engine()
        w.stdin.write(json.dumps({"text": text, "voice": self.voice, "path": str(path)}) + "\n")
        w.stdin.flush()
        reply = json.loads(w.stdout.readline() or '{"ok": false, "error": "the speech worker stopped"}')
        if not reply.get("ok"):
            raise RuntimeError(reply.get("error", "speech synthesis failed"))
        return float(reply["seconds"])

    def say(self, text: str) -> dict:
        """Speak text. Returns what happened and never raises: speech must not stop the robot side."""
        if not text.strip():
            return {"spoken": False, "error": "nothing to say"}
        with self._lock:
            self._n += 1
            out = self.out_dir / f"aira-r-{int(time.time() * 1000)}-{self._n}.wav"
            try:
                seconds = self.synth(text, out)
            except Exception as exc:
                return {"spoken": False, "error": f"speech synthesis failed: {exc}"}
            if not self.play:
                return {"spoken": False, "wav": str(out), "seconds": round(seconds, 2),
                        "error": "playback off"}
            exe = shutil.which("paplay")
            if not exe:
                return {"spoken": False, "wav": str(out), "error": "paplay is not installed (pulseaudio-utils)"}
            try:
                r = subprocess.run([exe, str(out)], capture_output=True, text=True, timeout=seconds + 15)
            except subprocess.TimeoutExpired:
                return {"spoken": False, "wav": str(out), "error": "audio playback timed out"}
            if r.returncode != 0:
                return {"spoken": False, "wav": str(out), "error": r.stderr.strip() or f"paplay exit {r.returncode}"}
            return {"spoken": True, "wav": str(out), "seconds": round(seconds, 2)}

    def close(self) -> None:
        if self._worker is not None and self._worker.poll() is None:
            self._worker.stdin.close()
            try:
                self._worker.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._worker.kill()


class Silent:
    """A speaker that only prints (text mode, or speech switched off)."""

    def say(self, text: str) -> dict:
        return {"spoken": False, "error": "speech off"}

    def close(self) -> None:
        pass
