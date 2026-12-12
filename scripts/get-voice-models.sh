#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Fetch AIRA-R's voice models, the same files and SHA-256 AIRA pins:
#   ggml-base.en.bin   whisper.cpp speech recognition, MIT (147,964,211 bytes)
#   kokoro-v1.0.onnx   Kokoro-82M speech, Apache-2.0 weights (325,532,387 bytes)
#   voices-v1.0.bin    Kokoro voice packs, Apache-2.0 (28,214,398 bytes)
# Prints the folder on the last line.
#
# If AIROXR_VOICE_MODELS names a folder holding these files with these
# SHA-256, it is used and nothing is downloaded (for example AIRUX's
# /srv/airux-work/models). Otherwise they are downloaded once into
# ~/.cache/airoxr-voice-models.
set -euo pipefail

MODELS=(
  "ggml-base.en.bin|147964211|a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002|https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.en.bin"
  "kokoro-v1.0.onnx|325532387|7d5df8ecf7d4b1878015a32686053fd0eebe2bc377234608764cc0ef3636a6c5|https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0/kokoro-v1.0.onnx"
  "voices-v1.0.bin|28214398|bca610b8308e8d99f32e6fe4197e7ec01679264efed0cac9140fe9c29f1fbf7d|https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0/voices-v1.0.bin"
)

check() { [ -f "$1" ] && [ "$(stat -c %s "$1")" = "$2" ] && echo "$3  $1" | sha256sum --quiet -c -; }

if [ -n "${AIROXR_VOICE_MODELS:-}" ]; then
    for m in "${MODELS[@]}"; do
        IFS='|' read -r file size sha _ <<< "$m"
        check "$AIROXR_VOICE_MODELS/$file" "$size" "$sha" ||
            { echo "get-voice-models: $AIROXR_VOICE_MODELS/$file is missing or not the pinned file" >&2; exit 1; }
    done
    echo "$AIROXR_VOICE_MODELS"
    exit 0
fi
DIR="${AIROXR_VOICE_DIR:-$HOME/.cache/airoxr-voice-models}"
mkdir -p "$DIR"
for m in "${MODELS[@]}"; do
    IFS='|' read -r file size sha url <<< "$m"
    check "$DIR/$file" "$size" "$sha" && continue
    curl -fL --retry 3 --silent --show-error -o "$DIR/$file.part" "$url"
    check "$DIR/$file.part" "$size" "$sha" ||
        { echo "get-voice-models: $file does not match the pinned SHA-256" >&2; rm -f "$DIR/$file.part"; exit 1; }
    mv "$DIR/$file.part" "$DIR/$file"
done
echo "$DIR"
