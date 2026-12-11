#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run the simulator's own tests (sim/test_*.py) with the given Python.
#
#   tests/run_sim_unit.sh <python>
#
# Exits 77 (CTest "skipped") when python lacks requirements-sim.txt, or 1 if
# AIROXR_REQUIRE_SIM=1 (as in CI).
set -uo pipefail

python="$1"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if ! "$python" -c 'import mujoco, pytest' 2>/dev/null; then
    echo "run_sim_unit: $python cannot import mujoco and pytest (requirements-sim.txt)" >&2
    [ "${AIROXR_REQUIRE_SIM:-0}" = 1 ] && exit 1
    exit 77
fi
exec "$python" -m pytest -q -p no:cacheprovider "$here/../sim"
