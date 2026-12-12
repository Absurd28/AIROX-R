#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build whisper.cpp's whisper-server (pinned: v1.9.5, the version AIRA uses),
# portable CPU build, static, into ~/.cache/airoxr-whisper. Prints the
# binary's path on the last line.
#
# If AIROXR_WHISPER_SERVER names an existing whisper-server, that one is used
# and nothing is built (for example AIRUX's /srv/airux-work/bin-whisper/
# whisper-server; its shared libraries sit beside it, so run it with
# LD_LIBRARY_PATH set to its folder).
set -euo pipefail

TAG="v1.9.5"
COMMIT="d1be6fde11ac6e0407606b4e42fe72d34add8037"
DIR="${AIROXR_WHISPER_DIR:-$HOME/.cache/airoxr-whisper}"

if [ -n "${AIROXR_WHISPER_SERVER:-}" ]; then
    [ -x "$AIROXR_WHISPER_SERVER" ] || { echo "get-whisper: $AIROXR_WHISPER_SERVER is not executable" >&2; exit 1; }
    echo "$AIROXR_WHISPER_SERVER"
    exit 0
fi
if [ -x "$DIR/bin/whisper-server" ]; then
    echo "$DIR/bin/whisper-server"
    exit 0
fi
mkdir -p "$DIR"
if [ ! -d "$DIR/src/.git" ]; then
    git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$TAG" \
        https://github.com/ggml-org/whisper.cpp.git "$DIR/src" >&2
fi
got="$(git -C "$DIR/src" rev-parse HEAD)"
if [ "$got" != "$COMMIT" ]; then
    echo "get-whisper: whisper.cpp $TAG is commit $got, expected $COMMIT" >&2
    exit 1
fi
cmake -S "$DIR/src" -B "$DIR/build" -DCMAKE_BUILD_TYPE=Release -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=OFF \
    -DWHISPER_BUILD_SERVER=ON -DWHISPER_BUILD_EXAMPLES=ON -DWHISPER_BUILD_TESTS=OFF -DWHISPER_SDL2=OFF >&2
cmake --build "$DIR/build" --config Release -j "$(nproc)" --target whisper-server >&2
install -D -m 0755 "$DIR/build/bin/whisper-server" "$DIR/bin/whisper-server"
"$DIR/bin/whisper-server" --help 2>&1 | head -2 >&2 || true
echo "$DIR/bin/whisper-server"
