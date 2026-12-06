# AIROX-R

AIROX-R is an open-source robotics OS family. One C++ framework, called
**Core**, runs on reused kernels from microcontrollers up to servers and
flight computers. It gives every robot the same message bus, a permission
broker enforced in code, a tamper-evident action log and health monitoring.
On larger machines a local AI assistant, AIRA-R, can propose actions, but it
is never part of a control loop and the broker decides what runs.

It follows the ideas of [AIRUX](https://github.com/Absurd28/AIRUX_OS): an
assistant that confirms before risky actions, does not act on things that
are not there, and checks the result before saying it is done.

> **Status: design phase (Phase 0).** Nothing here runs on a robot yet. The
> repository holds the design, the build skeleton and the first pieces of
> Core with unit tests. It is not certified for any safety use.

## Variants

| Variant | Runs on | Kernel |
| --- | --- | --- |
| **AIROX-R Nano** | Microcontrollers such as the ESP32-S3 | Zephyr |
| **AIROX-R Edge** | Single-board robot computers such as the Raspberry Pi 5 | Linux with PREEMPT_RT |
| **AIROX-R Server** | Fleet and cloud backend | Linux |
| **AIROX-R Space** | Satellite and CubeSat flight computers | F Prime on Zephyr or Linux, or cFS on RTEMS |
| **AIROX-R Air** | Drone companion computers beside PX4 or ArduPilot | Linux |

A Safe variant for certified industrial use may follow later, only with a
partner. The full reasoning, survey and roadmap are in
[docs/design.md](docs/design.md); key decisions are in
[docs/decisions](docs/decisions).

## Build and test on a Linux host

You need CMake 3.25 or newer, a C++17 compiler (GCC or Clang) and Python 3.9
or newer.

```sh
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements-dev.txt

cmake --preset edge-host
cmake --build --preset edge-host
ctest --preset edge-host
```

Each variant has a preset: `nano-host`, `edge-host`, `server-host`,
`space-host` and `air-host`. Host presets build Core with that variant's
configuration and run the unit tests on your machine. Board presets (for
example ESP32-S3 under Zephyr) come in Phase 1.

Core always builds as it must on a microcontroller: C++17, no exceptions, no
RTTI, warnings as errors. Code that passes the host build therefore fits
Nano too.

To change options interactively, run `cmake --build --preset edge-host
--target menuconfig` in a terminal.

## Layout

| Path | What it holds |
| --- | --- |
| `Kconfig`, `configs/` | Feature options and one defconfig per variant |
| `core/` | Core: `Result<T,E>`, action classes and the broker's decision rule |
| `tests/` | Host unit tests, run by CTest |
| `msgs/` | Message definitions in ROS 2 `.msg` syntax |
| `scripts/` | Build helpers (Kconfig to `config.h` and CMake) |
| `docs/` | Design study and decision records |

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md). To report a vulnerability, see
[SECURITY.md](SECURITY.md); please do not open a public issue for it.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
