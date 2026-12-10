# 4. Simulation first: the Phase 1 microcontroller node runs in QEMU

- Status: accepted
- Date: 2026-12-10

## Context

Phase 1 has to show Core working on two tiers: a Zephyr microcontroller node
and a Linux node exchanging typed messages through Zenoh, a stock ROS 2 node
receiving a topic from the microcontroller with no bridge, the permission
broker and action log, and the task watchdog. The design names an ESP32-S3
for Nano, but a board on a desk cannot run in CI, and hardware problems would
hide software ones.

The first plan (6 December) used Zephyr's `native_sim`, which runs the Zephyr
build as a Linux process and reaches the network through the host's sockets
(NSOS). It did not work with zenoh-pico 1.10.2 on Zephyr 4.5.0: Core needs
the full C++ library, which on `native_sim` means the host's glibc, and
zenoh-pico's Zephyr port then compiles against glibc's socket and pthread
headers instead of Zephyr's. Its TCP code fails to build, and its threads
would be host threads outside Zephyr's scheduler. Picolibc cannot be chosen
on `native_sim` together with the full C++ library.

## Decision

- The Phase 1 microcontroller node runs on **mps2/an385** (an Arm Cortex-M3
  with 4 MB of RAM and an SMSC LAN9220 Ethernet controller) in **QEMU**, with
  QEMU's user networking. No TAP device and no root access are needed: the
  guest is 10.0.2.15 and reaches the host, where the Zenoh router runs, at
  10.0.2.2. It uses picolibc, the Zephyr SDK's C++ library, Zephyr's own
  IPv4/TCP stack and its POSIX layer, as a real board would.
- Core's unit tests still run on `native_sim` and `qemu_cortex_m3` (no
  network needed).
- The checks are scripts that run locally and in CI:
  `tests/integration/two_tier.sh` (Zephyr node and Linux node through
  `zenohd` 1.10.2) and `tests/integration/ros2_interop.sh` (ROS 2 Lyrical with
  `rmw_zenoh_cpp`, in Docker).
- Real hardware (ESP32-S3) comes after the simulator works. It needs a board
  configuration and a network interface (Wi-Fi), not changes to Core.

## Consequences

- The two-tier and ROS 2 checks run on every push, without hardware.
- The simulated node is a Cortex-M, like the boards Nano targets, so memory
  and threading limits show up early (Zephyr's POSIX defaults of 5 mutexes
  and 5 condition variables were too few for zenoh-pico; `ZVFS_OPEN_MAX` had
  to be raised for sockets).
- QEMU without instruction counting does not keep real time: the guest clock
  advances in 10 ms ticks, so round-trip times measured in the guest mean
  nothing. Timing is measured on real hardware.
- Not exercised yet: Wi-Fi, flash, power loss, real radio latency and the
  ESP32-S3's memory map. These are the first things to test on a board.
