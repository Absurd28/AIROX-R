#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Make operator keys and signed confirmation tokens for AIROX-R.

A token approves one action on one target until it expires, once. Core's
TokenVerifier checks it (core/include/airoxr/token.hpp).

  airoxr-token.py keygen --out operator.key      # prints the public key (hex)
  airoxr-token.py pubkey --key operator.key
  airoxr-token.py sign --key operator.key --key-id 1 \\
      --action FlashFirmware --target node [--ttl 60]   # prints the token (hex)

The key file holds the 32-byte Ed25519 seed in hex. Keep it off the robot:
the robot only needs the public key. Needs PyNaCl (requirements-dev.txt).
"""
from __future__ import annotations

import argparse
import os
import secrets
import struct
import sys
import time
from pathlib import Path

NS_PER_SECOND = 1_000_000_000
NAME_BOUND = 64  # string<=64 in ConfirmationToken.msg


class _Cdr:
    """Just enough little-endian XCDR1 for ConfirmationToken."""

    def __init__(self) -> None:
        self.buf = bytearray(b"\x00\x01\x00\x00")

    def _align(self, n: int) -> None:
        while (len(self.buf) - 4) % n:
            self.buf.append(0)

    def string(self, s: str) -> None:
        data = s.encode("utf-8")
        if len(data) > NAME_BOUND:
            raise ValueError(f"'{s}' is longer than {NAME_BOUND} bytes")
        self._align(4)
        self.buf += struct.pack("<I", len(data) + 1) + data + b"\x00"

    def raw(self, data: bytes) -> None:
        self.buf += data

    def int32(self, v: int) -> None:
        self._align(4)
        self.buf += struct.pack("<i", v)

    def uint32(self, v: int) -> None:
        self._align(4)
        self.buf += struct.pack("<I", v)

    def uint8(self, v: int) -> None:
        self.buf += struct.pack("<B", v)


def encode_token(action: str, target: str, nonce: bytes, expires_ns: int, key_id: int) -> bytes:
    """CDR of airoxr_msgs/ConfirmationToken: the bytes the signature covers."""
    if len(nonce) != 16:
        raise ValueError("nonce must be 16 bytes")
    if not 0 <= key_id <= 255:
        raise ValueError("key id must be 0..255")
    sec, nanosec = divmod(expires_ns, NS_PER_SECOND)
    if not -(2**31) <= sec < 2**31:
        raise ValueError("expiry does not fit builtin_interfaces/Time (int32 seconds)")
    w = _Cdr()
    w.string(action)
    w.string(target)
    w.raw(nonce)
    w.int32(sec)
    w.uint32(nanosec)
    w.uint8(key_id)
    return bytes(w.buf)


def sign_token(seed: bytes, action: str, target: str, nonce: bytes, expires_ns: int,
               key_id: int) -> bytes:
    """CDR of airoxr_msgs/SignedConfirmation: the token, then its signature."""
    from nacl.signing import SigningKey  # imported here so --help works without PyNaCl

    token = encode_token(action, target, nonce, expires_ns, key_id)
    signature = SigningKey(seed).sign(token).signature
    # The nested token starts right after the header, so its bytes are the same;
    # the signature (uint8[64]) follows with no alignment.
    return token + signature


def public_key(seed: bytes) -> bytes:
    from nacl.signing import SigningKey

    return bytes(SigningKey(seed).verify_key)


def read_seed(path: Path) -> bytes:
    seed = bytes.fromhex(path.read_text(encoding="ascii").strip())
    if len(seed) != 32:
        raise ValueError(f"{path}: expected 32 bytes of hex")
    return seed


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)

    k = sub.add_parser("keygen", help="make an operator key")
    k.add_argument("--out", type=Path, required=True, help="key file to create")

    pk = sub.add_parser("pubkey", help="print a key's public key")
    pk.add_argument("--key", type=Path, required=True)

    s = sub.add_parser("sign", help="make a signed confirmation token")
    s.add_argument("--key", type=Path, required=True)
    s.add_argument("--key-id", type=int, required=True)
    s.add_argument("--action", required=True)
    s.add_argument("--target", required=True)
    s.add_argument("--ttl", type=float, default=60.0, help="seconds until it expires (default 60)")
    s.add_argument("--now-ns", type=int, help="current time in ns (default: this computer's clock)")
    s.add_argument("--nonce", help="16 bytes in hex (default: random)")

    args = p.parse_args(argv)
    try:
        if args.cmd == "keygen":
            if args.out.exists():
                raise ValueError(f"{args.out} exists; not overwriting")
            seed = secrets.token_bytes(32)
            fd = os.open(args.out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, "w", encoding="ascii") as f:
                f.write(seed.hex() + "\n")
            print(public_key(seed).hex())
        elif args.cmd == "pubkey":
            print(public_key(read_seed(args.key)).hex())
        else:
            now = args.now_ns if args.now_ns is not None else time.time_ns()
            nonce = bytes.fromhex(args.nonce) if args.nonce else secrets.token_bytes(16)
            expires = now + int(args.ttl * NS_PER_SECOND)
            print(sign_token(read_seed(args.key), args.action, args.target, nonce, expires,
                             args.key_id).hex())
    except (ValueError, OSError) as e:
        print(f"airoxr-token: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
