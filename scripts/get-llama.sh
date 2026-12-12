#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build llama.cpp's llama-server (pinned: v1.0.0, the version AIRUX uses), CPU
# only, into ~/.cache/airoxr-llama. Prints the binary's path on the last line.
#
# If AIROXR_LLAMA_SERVER names an existing llama-server, that one is used and
# nothing is built (for example AIRUX's /srv/airux-work/bin-cpu/llama-server).
# The model runs with --jinja and --reasoning off (thinking off for tool calls).
# No web UI: llama.cpp would otherwise download its unpinned "latest" UI build
# from Hugging Face while building, and AIRA-R only uses the HTTP API.
set -euo pipefail

TAG="v1.0.0"
COMMIT="b1b770d90d94cad9e9ea5b993bdbc383a522fb28"
DIR="${AIROXR_LLAMA_DIR:-$HOME/.cache/airoxr-llama}"

if [ -n "${AIROXR_LLAMA_SERVER:-}" ]; then
    [ -x "$AIROXR_LLAMA_SERVER" ] || { echo "get-llama: $AIROXR_LLAMA_SERVER is not executable" >&2; exit 1; }
    echo "$AIROXR_LLAMA_SERVER"
    exit 0
fi
if [ -x "$DIR/bin/llama-server" ]; then
    echo "$DIR/bin/llama-server"
    exit 0
fi
mkdir -p "$DIR"
if [ ! -d "$DIR/src/.git" ]; then
    git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$TAG" \
        https://github.com/ggml-org/llama.cpp.git "$DIR/src" >&2
fi
got="$(git -C "$DIR/src" rev-parse HEAD)"
if [ "$got" != "$COMMIT" ]; then
    echo "get-llama: llama.cpp $TAG is commit $got, expected $COMMIT" >&2
    exit 1
fi
cmake -S "$DIR/src" -B "$DIR/build" -DCMAKE_BUILD_TYPE=Release -DLLAMA_OPENSSL=OFF \
    -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_EXAMPLES=OFF -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=OFF \
    -DLLAMA_USE_PREBUILT_UI=OFF >&2
cmake --build "$DIR/build" --config Release -j "$(nproc)" --target llama-server >&2
install -D -m 0755 "$DIR/build/bin/llama-server" "$DIR/bin/llama-server"
"$DIR/bin/llama-server" --version >&2
echo "$DIR/bin/llama-server"
