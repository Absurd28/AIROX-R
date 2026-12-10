# SPDX-License-Identifier: Apache-2.0
# Shared helpers for the integration checks; sourced, not run.

AIROXR_REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
AIROXR_WS="${AIROXR_ZEPHYR_WS:-$HOME/.cache/airoxr-zephyr}"
AIROXR_PING_BUILD="$HOME/.cache/airoxr-ping-zephyr"
# The simulated microcontroller (QEMU, user networking). From inside it, the
# host is 10.0.2.2.
AIROXR_PING_BOARD="mps2/an385"
AIROXR_GUEST_HOST="10.0.2.2"
export ZEPHYR_BASE="$AIROXR_WS/zephyr"

# Wait up to 10 s for something to listen on 127.0.0.1:$1.
airoxr_wait_port() {
    for _ in $(seq 100); do
        (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null && return 0
        sleep 0.1
    done
    return 1
}

# Build apps/ping_zephyr for $AIROXR_PING_BOARD, talking to router $1;
# the log goes to $2. Zephyr's build breaks on a quote or space in the source
# path (see scripts/zephyr-test.sh), so a copy of the sources is built then.
airoxr_build_ping() {
    local locator="$1" log="$2" src="$AIROXR_REPO"
    case "$AIROXR_REPO" in
        *\'* | *\"* | *" "*)
            src="$HOME/.cache/airoxr-src"
            rm -rf "$src" && mkdir -p "$src"
            tar -C "$AIROXR_REPO" --exclude=./build --exclude=./.git -cf - . | tar -C "$src" -xf -
            ;;
    esac
    (cd "$AIROXR_WS" && west build -p auto -b "$AIROXR_PING_BOARD" -d "$AIROXR_PING_BUILD" \
        "$src/apps/ping_zephyr" -- -DCONFIG_AIROXR_ZENOH_LOCATOR="\"$locator\"") > "$log" 2>&1 || {
        tail -60 "$log"
        return 1
    }
}

# Start ping_zephyr in QEMU in the background, output to $1.
airoxr_run_ping() {
    (cd "$AIROXR_WS" && exec west build -d "$AIROXR_PING_BUILD" -t run) > "$1" 2>&1 &
    AIROXR_PING_PID=$!
}

airoxr_stop_ping() {
    pkill -f "qemu-system-arm.*$AIROXR_PING_BUILD" 2>/dev/null || true
    if [ -n "${AIROXR_PING_PID:-}" ]; then
        kill "$AIROXR_PING_PID" 2>/dev/null || true
    fi
}
