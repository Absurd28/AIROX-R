# 3. License under Apache-2.0

- Status: accepted
- Date: 2026-12-06

## Context

AIROX-R reuses and interoperates with Zephyr, NuttX, ROS 2, F Prime and cFS,
which are Apache-2.0, and must stay usable by companies building robots,
where patents are common. See [design.md](../design.md), section 6.5.

## Decision

AIROX-R is licensed under the Apache License 2.0.

## Consequences

- Contributors grant a patent licence that ends for anyone who sues over the
  code.
- Code can move between AIROX-R and the projects above.
- GPL components stay at arm's length: the Linux kernel is used unchanged and
  Core never goes into it; ArduPilot (GPLv3) is reached only over MAVLink;
  the seL4 kernel (GPLv2) would run as a separate binary.
- New files carry an `SPDX-License-Identifier: Apache-2.0` line.
