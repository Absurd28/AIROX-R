#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Write ports/esp8266/tests/relay_vectors.json: byte-exact relay messages
(the same ones tests/test_web.cpp checks) plus an ECDSA P-256 signing vector.

The ECDSA key is a fixed TEST key derived from a public string. It is not, and
must never be, a device key. Needs the 'cryptography' package.
"""
import hashlib
import json
import pathlib

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

OUT = pathlib.Path(__file__).resolve().parent.parent / "tests" / "relay_vectors.json"

nonce = bytes(range(32))
challenge = bytes([0x10, 1]) + nonce
request = bytes([0x12, 0x04, 0x03, 0x02, 0x01, 0x01, 0x01, 6]) + b"/a.css" + bytes([3]) + b'"x"'
sig_pattern = bytes(0xA0 + (i & 0x0F) for i in range(64))
auth = bytes([0x01]) + sig_pattern + bytes([5]) + b"0.1.0"
resp_head = bytes([0x02, 7, 0, 0, 0, 0x30, 0x01, 0x01, 0x03, 0x02, 0x01, 0x00, 8]) + b"text/css" + bytes([3]) + b'"e"'
resp_body = bytes([0x03, 7, 0, 0, 0]) + b"hello"
resp_end = bytes([0x04, 7, 0, 0, 0])

scalar = int.from_bytes(hashlib.sha256(b"airoxr relay TEST key, never a device key").digest(), "big")
key = ec.derive_private_key(scalar % (2**256 - 2**224 + 2**192 + 2**96 - 1), ec.SECP256R1())
pub = key.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
signed = b"airoxr-relay-v1" + nonce
r, s = decode_dss_signature(key.sign(signed, ec.ECDSA(hashes.SHA256())))
sig = r.to_bytes(32, "big") + s.to_bytes(32, "big")

vectors = {
    "comment": "Shared by tests/test_web.cpp (same bytes) and relay/test. Regenerate with scripts/make_relay_vectors.py.",
    "challenge": {"hex": challenge.hex(), "version": 1, "nonce": nonce.hex()},
    "request": {"hex": request.hex(), "id": 0x01020304, "method": "HEAD", "gzip": True,
                "path": "/a.css", "if_none_match": '"x"'},
    "auth": {"hex": auth.hex(), "signature": sig_pattern.hex(), "firmware": "0.1.0"},
    "resp_head": {"hex": resp_head.hex(), "id": 7, "status": 304, "gzip": True, "length": 0x00010203,
                  "content_type": "text/css", "etag": '"e"'},
    "resp_body": {"hex": resp_body.hex(), "id": 7, "body": "hello"},
    "resp_end": {"hex": resp_end.hex(), "id": 7},
    "ecdsa": {
        "test_key_only": True,
        "public_key": pub.hex(),
        "private_scalar": format(key.private_numbers().private_value, "064x"),
        "nonce": nonce.hex(),
        "signed_message": signed.hex(),
        "signature": sig.hex(),
    },
}
OUT.write_text(json.dumps(vectors, indent=2) + "\n", newline="\n")
print(f"wrote {OUT}")
