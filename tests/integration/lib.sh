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
AIROXR_TARGET=mps2

# The ESP32-S3 in Espressif's QEMU (scripts/zephyr-setup.sh --sdk --esp32s3).
# It has no network model, so it reaches the router over UART1, which QEMU
# connects to a host pty where zenohd (scripts/get-zenohd.sh --serial)
# listens. Zephyr's build looks for Espressif's QEMU here when configuring.
export ESPRESSIF_QEMU_PATH="${AIROXR_ESP_QEMU_DIR:-$HOME/.cache/airoxr-esp-qemu}/qemu/bin"
AIROXR_ZENOHD_SERIAL="${AIROXR_ZENOHD_SERIAL:-$HOME/.cache/airoxr-zenohd-serial/zenohd}"
# Espressif's QEMU paces received bytes to the programmed baud rate; at 115200
# (about 11 KB/s) the simulator's 300 samples/s queue up for seconds. The S3's
# UART goes to 5 Mbaud; the board files (apps/*/boards/esp32s3_*) must match.
AIROXR_S3_BAUD="${AIROXR_S3_BAUD:-921600}"
AIROXR_S3_LOCATOR="serial/uart@60010000#baudrate=$AIROXR_S3_BAUD"

# Switch the scripts' Zephyr board from mps2/an385 to the S3.
airoxr_use_esp32s3() {
    AIROXR_TARGET=esp32s3
    AIROXR_PING_BOARD="esp32s3_devkitc/esp32s3/procpu/qemu"
    AIROXR_PING_BUILD="$HOME/.cache/airoxr-ping-esp32s3"
    AIROXR_BASE_BUILD="$HOME/.cache/airoxr-base-esp32s3"
}

# QEMU arguments for an S3 build in $1 (nothing for mps2/an385): start halted,
# a monitor socket in the build directory, UART0 on stdout, UART1 on a new
# pty. Zephyr reads QEMU_EXTRA_FLAGS when the build is configured, so the
# build functions pass it to west build.
airoxr_qemu_flags() {
    [ "$AIROXR_TARGET" = esp32s3 ] || return 0
    # mon:stdio, not stdio: with stdin on /dev/null, a plain stdio UART prints nothing.
    echo "-S -monitor unix:$1/qemu-mon.sock,server,nowait -serial mon:stdio -serial pty"
}

# Boot the S3 build in $1 (configured with airoxr_qemu_flags), output to $2.
# Sets AIROXR_S3_PID, AIROXR_S3_PTY (UART1) and AIROXR_S3_MON. The CPU waits
# until airoxr_s3_continue, so the router and the host nodes can be up first.
airoxr_s3_start() {
    AIROXR_S3_MON="$1/qemu-mon.sock"
    rm -f "$AIROXR_S3_MON"
    (cd "$AIROXR_WS" && exec setsid west build -d "$1" -t run) > "$2" 2>&1 < /dev/null &
    AIROXR_S3_PID=$!
    AIROXR_S3_PTY=""
    for _ in $(seq 300); do
        AIROXR_S3_PTY="$(grep -aEo "/dev/pts/[0-9]+ \(label serial1\)" "$2" | head -1 | cut -d' ' -f1 || true)"
        [ -n "$AIROXR_S3_PTY" ] && [ -S "$AIROXR_S3_MON" ] && return 0
        sleep 0.1
    done
    echo "lib: QEMU gave UART1 no pty"; tail -20 "$2"
    return 1
}

# Wait until zenohd (log $1) listens on the S3's pty, then 2 s more: QEMU only
# notices about once a second that the pty's other end is open, and drops the
# UART's output until then. zenoh-pico sends its serial INIT frame once and
# then waits for the reply without resending, so a dropped INIT hangs the board.
airoxr_s3_wait_router() {
    for _ in $(seq 100); do
        grep -aq "reached at: serial/" "$1" && { sleep 2; return 0; }
        sleep 0.1
    done
    echo "lib: zenohd is not listening on $AIROXR_S3_PTY"
    return 1
}

airoxr_s3_continue() {
    python3 -c 'import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b"cont\n")
s.close()' "$AIROXR_S3_MON"
}

airoxr_s3_stop() {
    if [ -n "${AIROXR_S3_PID:-}" ]; then
        kill -- "-$AIROXR_S3_PID" 2>/dev/null || true
        wait "$AIROXR_S3_PID" 2>/dev/null || true
        AIROXR_S3_PID=""
    fi
    rm -f "${AIROXR_S3_MON:-}"
}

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
    (cd "$AIROXR_WS" && QEMU_EXTRA_FLAGS="$(airoxr_qemu_flags "$AIROXR_PING_BUILD")" \
        west build -p auto -b "$AIROXR_PING_BOARD" -d "$AIROXR_PING_BUILD" \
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
    airoxr_s3_stop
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
    (cd "$AIROXR_WS" && QEMU_EXTRA_FLAGS="$(airoxr_qemu_flags "$AIROXR_BASE_BUILD")" \
        west build -p auto -b "$AIROXR_PING_BOARD" -d "$AIROXR_BASE_BUILD" \
        "$src/apps/base_controller" -- \
        -DCONFIG_AIROXR_ZENOH_LOCATOR="\"$locator\"" \
        -DCONFIG_AIROXR_BASE_OPERATOR_KEY="\"$key\"" \
        -DCONFIG_AIROXR_APP_SNTP_SERVER="\"$AIROXR_GUEST_HOST:$AIROXR_SNTP_PORT\"" \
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
    airoxr_s3_stop
    pkill -f "qemu-system-arm.*$AIROXR_BASE_BUILD" 2>/dev/null || true
    for pid in "${AIROXR_BASE_PID:-}" "${AIROXR_SNTP_PID:-}"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
    done
}

# AIROX-R Edge in QEMU's arm64 virt machine (edge/image). The test image and
# its keys (operator and SSH, made for testing only) are kept in
# AIROXR_EDGE_TEST; tests/integration/edge_vm.sh --build makes them. The
# guest's SSH and its Zenoh router are forwarded to these host ports.
AIROXR_EDGE_TEST="${AIROXR_EDGE_TEST:-$HOME/.cache/airoxr-edge-test}"
AIROXR_EDGE_IMAGE="${AIROXR_EDGE_IMAGE:-$AIROXR_EDGE_TEST/edge-test.qcow2}"
export AIROXR_EDGE_SSH_PORT="${AIROXR_EDGE_SSH_PORT:-2222}"
export AIROXR_EDGE_ZENOH_PORT="${AIROXR_EDGE_ZENOH_PORT:-7448}"
AIROXR_EDGE_SSH_OPTS=(-i "$AIROXR_EDGE_TEST/id_ed25519" -o StrictHostKeyChecking=no
                      -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o BatchMode=yes
                      -o ConnectTimeout=20)

airoxr_edge_ssh() { ssh "${AIROXR_EDGE_SSH_OPTS[@]}" -p "$AIROXR_EDGE_SSH_PORT" ubuntu@127.0.0.1 "$@"; }
# airoxr_edge_put LOCAL... REMOTE_DIR
airoxr_edge_put() {
    local dest="${*: -1}"
    scp -q "${AIROXR_EDGE_SSH_OPTS[@]}" -P "$AIROXR_EDGE_SSH_PORT" "${@:1:$#-1}" "ubuntu@127.0.0.1:$dest"
}

# Wait for the guest's SSH (AIROXR_EDGE_BOOT_TIMEOUT seconds, default 900).
airoxr_edge_wait_ssh() {
    local deadline=$(( $(date +%s) + ${AIROXR_EDGE_BOOT_TIMEOUT:-900} ))
    while [ "$(date +%s)" -lt "$deadline" ]; do
        airoxr_edge_ssh true 2>/dev/null && return 0
        kill -0 "$AIROXR_EDGE_PID" 2>/dev/null || { echo "lib: QEMU exited"; return 1; }
        sleep 2
    done
    echo "lib: no SSH from the Edge guest"
    return 1
}

# Boot image $1 on a new copy-on-write layer in directory $2 (console in
# $2/console.log). Sets AIROXR_EDGE_PID; returns once SSH answers.
airoxr_edge_boot() {
    bash "$AIROXR_REPO/edge/image/run-qemu.sh" overlay "$1" "$2/disk.qcow2"
    AIROXR_EDGE_PID="$(bash "$AIROXR_REPO/edge/image/run-qemu.sh" start "$2/disk.qcow2" "$2/console.log")"
    airoxr_edge_wait_ssh
}

# Reboot the guest and wait for SSH again.
airoxr_edge_reboot() {
    airoxr_edge_ssh sudo systemctl reboot 2>/dev/null || true
    sleep 10
    airoxr_edge_wait_ssh
}

# Power the guest off (QEMU exits), or kill QEMU after 120 s.
airoxr_edge_stop() {
    [ -n "${AIROXR_EDGE_PID:-}" ] || return 0
    airoxr_edge_ssh sudo systemctl poweroff 2>/dev/null || true
    for _ in $(seq 120); do
        kill -0 "$AIROXR_EDGE_PID" 2>/dev/null || { AIROXR_EDGE_PID=""; return 0; }
        sleep 1
    done
    kill "$AIROXR_EDGE_PID" 2>/dev/null || true
    AIROXR_EDGE_PID=""
}

# --- The ESP32-S3 rover under MCUboot -----------------------------------------
# apps/base_controller with CONFIG_AIROXR_BASE_UPDATES (updates.conf), for
# s3_rover_update.sh and fleet_rollout.sh.

# airoxr_s3_build_rover DIR VERSION SIGNING_KEY OPERATOR_KEY LOG [-D...]
# Sysbuild: DIR/base_controller/zephyr/zephyr.signed.bin is the update image,
# DIR/base_controller/zephyr/flash_image.bin is MCUboot plus this image (the
# factory flash). The board's router is its UART1, its clock the bus.
airoxr_s3_build_rover() {
    local dir="$1" v="$2" key="$3" op="$4" log="$5" src
    shift 5
    src="$(airoxr_src)"
    (cd "$AIROXR_WS" && west build --pristine always --sysbuild \
        -b esp32s3_devkitc/esp32s3/procpu/qemu -d "$dir" "$src/apps/base_controller" -- \
        -Dbase_controller_EXTRA_CONF_FILE=updates.conf \
        -DSB_CONF_FILE="$src/apps/base_controller/sysbuild-updates.conf" \
        -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="\"$key\"" \
        -DCONFIG_AIROXR_UPDATE_VERSION="\"$v\"" \
        -DCONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION="\"$v+0\"" \
        -DCONFIG_AIROXR_BASE_OPERATOR_KEY="\"$op\"" \
        -DCONFIG_AIROXR_REQUIRE_PHYSICAL_ARM=n "$@") > "$log" 2>&1 || {
        tail -60 "$log"
        return 1
    }
    grep -q "^CONFIG_AIROXR_BASE_UPDATES=y" "$dir/base_controller/zephyr/.config" || {
        echo "lib: $dir was built without CONFIG_AIROXR_BASE_UPDATES"
        return 1
    }
}

# airoxr_s3_rover_board FLASH DIR CONNECT  (run it in the background)
# The rover's power supply. Each power-on is a fresh QEMU process on the same
# flash file: Espressif's QEMU does not boot an app whose flash layout changed
# after a reset inside one process (see ota_rollback.sh). When the board says
# "base_controller: restarting", it is powered off and on again; MCUboot then
# swaps, tests or reverts on its own, as on a chip. UART1 gets a new pty each
# time, so a serial router runs per boot (DIR/serial-N.log), linked to the
# robot's own router at CONNECT, which stays up for everything else. Console:
# DIR/board-N.log. The board starts once the serial router is listening.
airoxr_s3_rover_board() {
    local flash="$1" dir="$2" connect="$3" n=0 log mon pty qpid zpid
    local qemu="$ESPRESSIF_QEMU_PATH/qemu-system-xtensa"
    trap '[ -n "${qpid:-}" ] && kill -- "-$qpid" 2>/dev/null; [ -n "${zpid:-}" ] && kill "$zpid" 2>/dev/null; exit 0' TERM INT
    while :; do
        n=$((n + 1))
        log="$dir/board-$n.log"
        mon="$dir/qemu-mon.sock"
        rm -f "$mon"
        setsid "$qemu" -nographic -machine esp32s3 -drive "file=$flash,if=mtd,format=raw" -S \
            -monitor "unix:$mon,server,nowait" -serial mon:stdio -serial pty < /dev/null > "$log" 2>&1 &
        qpid=$!
        pty=""
        for _ in $(seq 100); do
            pty="$(grep -aEo "/dev/pts/[0-9]+ \(label serial1\)" "$log" | head -1 | cut -d' ' -f1 || true)"
            [ -n "$pty" ] && [ -S "$mon" ] && break
            sleep 0.1
        done
        [ -n "$pty" ] || { echo "lib: QEMU gave UART1 no pty (boot $n)" >> "$log"; return 1; }
        "$AIROXR_ZENOHD_SERIAL" --listen "serial/$pty#baudrate=$AIROXR_S3_BAUD" --connect "$connect" \
            --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' > "$dir/serial-$n.log" 2>&1 &
        zpid=$!
        airoxr_s3_wait_router "$dir/serial-$n.log" >> "$log" || return 1
        python3 -c 'import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b"cont\n")
s.close()' "$mon"
        while kill -0 "$qpid" 2>/dev/null; do
            grep -aq "base_controller: restarting" "$log" && break
            sleep 0.2
        done
        kill -- "-$qpid" 2>/dev/null || true
        kill "$zpid" 2>/dev/null || true
        wait "$qpid" "$zpid" 2>/dev/null || true
        qpid=""
        zpid=""
    done
}

# airoxr_s3_console DIR PATTERN COUNT SECONDS: the rover's console (all boots)
# has shown PATTERN at least COUNT times.
airoxr_s3_console() {
    for _ in $(seq $(($4 * 5))); do
        [ "$(cat "$1"/board-*.log 2>/dev/null | grep -ac -- "$2" || true)" -ge "$3" ] && return 0
        sleep 0.2
    done
    return 1
}
