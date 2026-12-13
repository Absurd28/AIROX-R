#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""airoxr-fleet: AIROX-R's fleet server (fleet/airoxr_fleet). See its --help.

Needs requirements-fleet.txt (python-tuf), and for rollouts and status
eclipse-zenoh and rosbags (requirements-sim.txt, requirements-dev.txt).
"""
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "fleet"))
sys.path.insert(0, str(REPO / "assistant"))

from airoxr_fleet.cli import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
