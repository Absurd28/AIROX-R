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

# The sources to hand to west: the repo, or a copy of it when its path has a
# quote or a space (which Zephyr's build cannot take; see airoxr_build_ping).
airoxr_src() {
    local src="$AIROXR_REPO"
    case "$AIROXR_REPO" in
        *\'* | *\"* | *" "*)
            src="$HOME/.cache/airoxr-src"
            rm -rf "$src" && mkdir -p "$src"
            tar -C "$AIROXR_REPO" --exclude=./build --exclude=./.git -cf - . | tar -C "$src" -xf -
            ;;
    esac
    echo "$src"
}

# apps/base_controller for $AIROXR_PING_BOARD. Its wall clock comes from the
# test SNTP server (tests/integration/sntp_server.py) on the host.
AIROXR_BASE_BUILD="$HOME/.cache/airoxr-base-zephyr"
AIROXR_SNTP_PORT="${AIROXR_SNTP_PORT:-7123}"

# Build it, talking to router $1, trusting operator key $2; the log goes to $3.
airoxr_build_base() {
    local locator="$1" key="$2" log="$3" src
    src="$(airoxr_src)"
    (cd "$AIROXR_WS" && west build -p auto -b "$AIROXR_PING_BOARD" -d "$AIROXR_BASE_BUILD" \
        "$src/apps/base_controller" -- \
        -DCONFIG_AIROXR_ZENOH_LOCATOR="\"$locator\"" \
        -DCONFIG_AIROXR_BASE_OPERATOR_KEY="\"$key\"" \
        -DCONFIG_AIROXR_BASE_SNTP_SERVER="\"$AIROXR_GUEST_HOST:$AIROXR_SNTP_PORT\"" \
        -DCONFIG_AIROXR_BASE_FAULT_INJECTION=y) > "$log" 2>&1 || {
        tail -60 "$log"
        return 1
    }
}

# Start the SNTP server (python $2) and base_controller in QEMU, output to $1.
airoxr_run_base() {
    "$2" "$AIROXR_REPO/tests/integration/sntp_server.py" "$AIROXR_SNTP_PORT" > "$1.sntp" 2>&1 &
    AIROXR_SNTP_PID=$!
    (cd "$AIROXR_WS" && exec west build -d "$AIROXR_BASE_BUILD" -t run) > "$1" 2>&1 &
    AIROXR_BASE_PID=$!
}

airoxr_stop_base() {
    pkill -f "qemu-system-arm.*$AIROXR_BASE_BUILD" 2>/dev/null || true
    for pid in "${AIROXR_BASE_PID:-}" "${AIROXR_SNTP_PID:-}"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
    done
}
