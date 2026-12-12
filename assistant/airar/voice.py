# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRA's aira/voice.py (AIRUX, MIT, Copyright (c) 2026 Aryan Mitra; see NOTICE).
"""AIRA-R by voice: push-to-talk -> whisper.cpp -> AIRA-R -> Kokoro.

Hearing is allowed to fail, never unsafely:
- a spoken "stop", "halt" or "freeze" goes straight to the stop shortcut, without the model
  (typed stop and Ctrl-C keep working when speech recognition is down);
- your yes to a move counts only when it is a short yes phrase on its own; anything else,
  silence included, is no;
- arming is never done by voice: it needs the operator's signed approval in their confirmer;
- noise and silence never reach the model.
Speech recognition is whisper.cpp's whisper-server on this machine; nothing leaves it.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import signal
import subprocess
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path

DIDNT_CATCH = "Sorry, I didn't catch that."
# Words a robot operator says that a general speech model may mishear; whisper takes them as a
# prompt. The robot's own place and sensor names are added (vocabulary()).
BASE_WORDS = ("AIRA-R, rover, robot, base, arm, disarm, stop, halt, freeze, go to, drive, move, turn, "
              "metres, meters, degrees, left, right, forward, backward, slowly, odometry, IMU, wheel")

# whisper's markers for non-speech ("[BLANK_AUDIO]", "(wind blowing)"), dots, or nothing
NON_SPEECH = re.compile(r"^\s*(?:\[[^\]]*\]|\([^)]*\)|\*[^*]*\*|[.\s…-]*)\s*$")

# A yes to a move: a short yes phrase on its own, optionally with "please" or a name.
YES_RE = re.compile(
    r"^\s*(?:yes|yeah|yep|yup|sure|go ahead|do it|confirm(?:ed)?|affirmative|okay go|ok go)"
    r"(?:\s*[,.]?\s*(?:please|go ahead|do it|aira-?r|boss))?[\s.!,]*$", re.I)
NEGATION = re.compile(r"\b(?:no|not|don'?t|do not|never|wait|stop|cancel|hold|halt|freeze|nope)\b", re.I)


def vocabulary(places: list[str], sensors: list[str]) -> str:
    """The prompt for whisper: robot words plus this robot's places and sensors."""
    extra = ", ".join(sorted({*places, *sensors}))
    return f"{BASE_WORDS}. Places and sensors: {extra}." if extra else BASE_WORDS + "."


def canonical_names(text: str, names: list[str]) -> str:
    """Write this robot's own names as they are spelled: an underscore cannot be heard, so
    whisper writes "left_wheel" as "left-wheel" or "left wheel". Only known names change."""
    for name in sorted(names, key=len, reverse=True):
        parts = [re.escape(p) for p in re.split(r"[_\s-]+", name) if p]
        if len(parts) < 2:
            continue
        text = re.sub(r"(?<![\w-])" + r"[\s_-]+".join(parts) + r"(?![\w-])", name, text, flags=re.I)
    return text


def heard_speech(text: str) -> bool:
    """False for whisper's non-speech markers, dots and empty transcripts."""
    return bool(text) and not NON_SPEECH.match(text) and bool(re.search(r"[A-Za-z0-9]", text))


def is_yes(text: str) -> bool:
    """Only a short yes on its own is a yes; "yes, but wait", "no", silence or a sentence is no."""
    return bool(YES_RE.match(text)) and not NEGATION.search(text)


def spoken_text(reply: str) -> str:
    """What AIRA-R says aloud: the screen keeps the "Verified:" lines, speech skips them."""
    lines = [ln.strip() for ln in reply.splitlines()]
    return " ".join(ln for ln in lines if ln and not ln.startswith("Verified:")).strip()


class STTError(RuntimeError):
    pass


class Transcriber:
    """Client for whisper.cpp's whisper-server (/inference), stdlib multipart upload."""

    def __init__(self, url: str | None = None, prompt: str = BASE_WORDS, timeout: float = 60):
        self.url = (url or os.environ.get("AIROXR_STT_URL", "http://127.0.0.1:8082")).rstrip("/")
        self.prompt = prompt
        self.timeout = timeout

    def transcribe(self, wav: Path) -> str:
        boundary = uuid.uuid4().hex
        parts = []
        for name, value in (("response_format", "json"), ("temperature", "0"), ("language", "en"),
                            ("prompt", self.prompt)):
            parts.append(f'--{boundary}\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n'
                         f"{value}\r\n".encode())
        parts.append(f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{wav.name}"\r\n'
                     f"Content-Type: audio/wav\r\n\r\n".encode() + wav.read_bytes() + b"\r\n")
        parts.append(f"--{boundary}--\r\n".encode())
        req = urllib.request.Request(self.url + "/inference", data=b"".join(parts),
                                     headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as r:
                return " ".join(json.loads(r.read()).get("text", "").split())
        except (urllib.error.URLError, TimeoutError, ConnectionError, ValueError, OSError) as exc:
            raise STTError(f"speech recognition is unavailable at {self.url} ({exc})") from exc


class Recorder:
    """Records the default microphone with parecord (PulseAudio/PipeWire) until stopped."""

    def __init__(self, out_dir: Path):
        self.out_dir = out_dir
        self.proc: subprocess.Popen | None = None
        self.path: Path | None = None

    def start(self) -> Path:
        exe = shutil.which("parecord")
        if not exe:
            raise STTError("parecord is not installed (package pulseaudio-utils)")
        self.out_dir.mkdir(parents=True, exist_ok=True)
        self.path = self.out_dir / f"ptt-{int(time.time() * 1000)}.wav"
        self.proc = subprocess.Popen([exe, "--channels=1", "--rate=16000", "--format=s16le",
                                      "--file-format=wav", str(self.path)], stderr=subprocess.PIPE)
        return self.path

    def stop(self) -> Path:
        if self.proc is None or self.path is None:
            raise STTError("not recording")
        self.proc.send_signal(signal.SIGINT)
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.proc = None
        return self.path


class Ears:
    """Turns one recording into text, or None with the reason spoken back."""

    def __init__(self, transcriber: Transcriber, names: list[str] | None = None):
        self.stt = transcriber
        self.names = list(names or [])

    def hear(self, wav: Path) -> tuple[str | None, str]:
        """(text, "") when speech was heard; (None, what to say) when not."""
        try:
            text = self.stt.transcribe(wav)
        except STTError as exc:
            return None, f"I couldn't hear that: {exc}. You can still type, and typing stop always works."
        if not heard_speech(text):
            return None, DIDNT_CATCH
        return canonical_names(text, self.names), ""
