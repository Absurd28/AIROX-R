#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Fetch AIRA-R lite's model: Qwen3.5-2B, 4-bit (Q4_K_M) GGUF, Apache-2.0, the
# same file and SHA-256 AIRUX pins (from the publisher). Prints its path on
# the last line.
#
# If AIROXR_MODEL names a file with that SHA-256, it is used and nothing is
# downloaded (for example AIRUX's /srv/airux-work/models/...). Otherwise the
# file (1,280,835,840 bytes) is downloaded once into ~/.cache/airoxr-models.
set -euo pipefail

FILE="Qwen3.5-2B-Q4_K_M.gguf"
URL="https://huggingface.co/unsloth/Qwen3.5-2B-GGUF/resolve/main/$FILE"
SIZE=1280835840
SHA256="aaf42c8b7c3cab2bf3d69c355048d4a0ee9973d48f16c731c0520ee914699223"
DIR="${AIROXR_MODEL_DIR:-$HOME/.cache/airoxr-models}"

check() { [ "$(stat -c %s "$1")" = "$SIZE" ] && echo "$SHA256  $1" | sha256sum --quiet -c -; }

if [ -n "${AIROXR_MODEL:-}" ]; then
    check "$AIROXR_MODEL" || { echo "get-model: $AIROXR_MODEL is not the pinned $FILE" >&2; exit 1; }
    echo "$AIROXR_MODEL"
    exit 0
fi
mkdir -p "$DIR"
if [ -f "$DIR/$FILE" ] && check "$DIR/$FILE"; then
    echo "$DIR/$FILE"
    exit 0
fi
curl -fL --retry 3 --silent --show-error -o "$DIR/$FILE.part" "$URL"
check "$DIR/$FILE.part" || { echo "get-model: the download does not match the pinned SHA-256" >&2;
                             rm -f "$DIR/$FILE.part"; exit 1; }
mv "$DIR/$FILE.part" "$DIR/$FILE"
echo "$DIR/$FILE"
