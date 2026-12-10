#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run a command with a private Zenoh router on a free local port; the command
# gets the router's address in AIROXR_ZENOH_LOCATOR.
#
#   tests/with_zenohd.sh <path-to-zenohd> <command> [args...]
#
# Exits 77 (CTest "skipped") when zenohd is missing, or 1 if
# AIROXR_REQUIRE_ZENOHD=1 (as in CI, so the test cannot silently not run).
set -uo pipefail

zenohd="$1"
shift
if [ ! -x "$zenohd" ]; then
    echo "with_zenohd: no zenohd at '$zenohd' (scripts/get-zenohd.sh fetches it)" >&2
    [ "${AIROXR_REQUIRE_ZENOHD:-0}" = 1 ] && exit 1
    exit 77
fi

port="$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')"
log="$(mktemp)"
"$zenohd" --listen "tcp/127.0.0.1:$port" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
    > "$log" 2>&1 &
router=$!
trap 'kill "$router" 2>/dev/null; wait "$router" 2>/dev/null; rm -f "$log"' EXIT

for _ in $(seq 100); do
    if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
        break
    fi
    if ! kill -0 "$router" 2>/dev/null; then
        echo "with_zenohd: zenohd exited:" >&2
        cat "$log" >&2
        exit 1
    fi
    sleep 0.1
done

AIROXR_ZENOH_LOCATOR="tcp/127.0.0.1:$port" "$@"
