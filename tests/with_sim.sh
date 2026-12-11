#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run a command next to the MuJoCo simulator (sim/airoxr_sim.py), connected to
# the router in AIROXR_ZENOH_LOCATOR (run this under tests/with_zenohd.sh).
#
#   tests/with_sim.sh <python> <robot> <command> [args...]
#
# Exits 77 (CTest "skipped") when python lacks mujoco or zenoh
# (pip install -r requirements-sim.txt), or 1 if AIROXR_REQUIRE_SIM=1.
set -uo pipefail

python="$1"
robot="$2"
shift 2
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if ! "$python" -c 'import mujoco, zenoh' 2>/dev/null; then
    echo "with_sim: $python cannot import mujoco and zenoh (requirements-sim.txt)" >&2
    [ "${AIROXR_REQUIRE_SIM:-0}" = 1 ] && exit 1
    exit 77
fi
: "${AIROXR_ZENOH_LOCATOR:?run under tests/with_zenohd.sh}"

log="$(mktemp)"
"$python" "$here/../sim/airoxr_sim.py" --connect "$AIROXR_ZENOH_LOCATOR" --robot "$robot" \
    > "$log" 2>&1 &
sim=$!
trap 'kill "$sim" 2>/dev/null; wait "$sim" 2>/dev/null; echo "--- simulator ---"; cat "$log"; rm -f "$log"' EXIT

for _ in $(seq 150); do
    grep -q "airoxr_sim: running" "$log" && break
    if ! kill -0 "$sim" 2>/dev/null; then
        echo "with_sim: the simulator exited" >&2
        exit 1
    fi
    sleep 0.1
done

"$@"
