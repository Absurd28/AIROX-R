#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare Core's crypto with independent Python implementations.

- SHA-256: 200 random inputs (and every padding boundary) against hashlib.
- Tokens: made by scripts/airoxr-token.py with PyNaCl, checked by Core's
  TokenVerifier, including forged, expired, mismatched and replayed ones.
- Action log hash: SHA-256 of the record's CDR, recomputed with hashlib.

  check_crypto.py --tool build/.../crypto_tool --token-script scripts/airoxr-token.py
"""
from __future__ import annotations

import argparse
import hashlib
import random
import subprocess
import sys
import tempfile
from pathlib import Path

NS = 1_000_000_000
NOW = 1_800_000_000 * NS


def run(cmd: list[str], data: bytes | None = None) -> str:
    out = subprocess.run(cmd, input=data, capture_output=True, check=True)
    return out.stdout.decode().strip()


def check_sha256(tool: str) -> int:
    rng = random.Random(20261206)
    lengths = [0, 1, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 129, 1000, 4096, 4097]
    lengths += [rng.randrange(0, 3000) for _ in range(200 - len(lengths))]
    bad = 0
    for n in lengths:
        data = rng.randbytes(n)
        if run([tool, "sha256"], data) != hashlib.sha256(data).hexdigest():
            print(f"sha256 mismatch for a {n}-byte input", file=sys.stderr)
            bad += 1
    print(f"sha256: {len(lengths) - bad}/{len(lengths)} inputs match hashlib")
    return bad


def check_tokens(tool: str, script: str) -> int:
    with tempfile.TemporaryDirectory() as tmp:
        key = Path(tmp) / "operator.key"
        other = Path(tmp) / "intruder.key"
        pub = run([sys.executable, script, "keygen", "--out", str(key)])
        run([sys.executable, script, "keygen", "--out", str(other)])

        def token(key_file: Path = key, key_id: int = 1, action: str = "FlashFirmware",
                  target: str = "node", ttl: float = 60, nonce: str | None = None) -> str:
            cmd = [sys.executable, script, "sign", "--key", str(key_file), "--key-id", str(key_id),
                   "--action", action, "--target", target, "--ttl", str(ttl),
                   "--now-ns", str(NOW)]
            if nonce:
                cmd += ["--nonce", nonce]
            return run(cmd)

        good = token()
        tampered = good[:-2] + format(int(good[-2:], 16) ^ 1, "02x")
        cases = [
            ("valid", good, "ok"),
            ("replayed", good, "replayed"),
            ("signature edited", tampered, "bad-signature"),
            ("signed by another key", token(key_file=other), "bad-signature"),
            ("unknown key id", token(key_id=2), "unknown-key"),
            ("other target", token(target="axis/0"), "wrong-target"),
            ("other action", token(action="Reboot"), "wrong-action"),
            ("expired", token(ttl=-1), "expired"),
            ("lives too long", token(ttl=10 * 24 * 3600), "too-long-lived"),
            ("truncated", good[:40], "malformed"),
            ("valid, fixed nonce", token(nonce="00" * 16), "ok"),
        ]
        out = run([tool, "verify-tokens", pub, "1", str(NOW), "FlashFirmware", "node"]
                  + [c[1] for c in cases]).splitlines()
    bad = 0
    for (name, _, want), got in zip(cases, out):
        if got != want:
            print(f"token '{name}': expected {want}, got {got}", file=sys.stderr)
            bad += 1
    if len(out) != len(cases):
        print(f"tokens: expected {len(cases)} results, got {len(out)}", file=sys.stderr)
        bad += 1
    print(f"tokens: {len(cases) - bad}/{len(cases)} cases as expected")
    return bad


def check_record_hash(tool: str) -> int:
    cdr_hex, hash_hex = run([tool, "record-hash"]).split()
    if hashlib.sha256(bytes.fromhex(cdr_hex)).hexdigest() != hash_hex:
        print("action record hash differs from hashlib's", file=sys.stderr)
        return 1
    print("action record hash: matches hashlib")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--tool", required=True)
    p.add_argument("--token-script", required=True)
    args = p.parse_args()
    try:
        import nacl  # noqa: F401
    except ImportError:
        print("PyNaCl is missing: pip install -r requirements-dev.txt", file=sys.stderr)
        return 1
    bad = check_sha256(args.tool) + check_tokens(args.tool, args.token_script)
    bad += check_record_hash(args.tool)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
