#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A scripted stand-in for llama-server, for end-to-end checks of AIRA-R's plumbing without a model.

Serves POST /v1/chat/completions on 127.0.0.1:PORT. Each request without a seed takes the next
step from the script (a JSON list of {"tool": ..., "args": ...}); a request with a seed (an
agreement sample, layer 5) repeats the last step. When the script runs out it answers HTTP 500.

  scripted_llm.py --port 18080 --script steps.json
"""
from __future__ import annotations

import argparse
import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--port", type=int, required=True)
    p.add_argument("--script", type=Path, required=True)
    args = p.parse_args()
    steps = json.loads(args.script.read_text(encoding="utf-8"))
    lock = threading.Lock()
    state = {"last": None}

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self) -> None:  # noqa: N802 (http.server's name)
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
            with lock:
                if body.get("seed") is not None and state["last"] is not None:
                    step = state["last"]
                elif steps:
                    step = state["last"] = steps.pop(0)
                else:
                    step = None
            if step is None:
                self.send_response(500)
                self.end_headers()
                self.wfile.write(b"script finished")
                return
            out = json.dumps({"choices": [{"message": {"role": "assistant", "content": json.dumps(step)}}],
                              "timings": {}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)

        def log_message(self, *a) -> None:
            pass

    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
