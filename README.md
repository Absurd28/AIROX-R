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

> **Status: Phase 0 (foundations).** Nothing here runs on a robot yet. The
> repository holds the design, the build system, the first pieces of Core
> (the broker's decision rule, CDR messages generated from `.msg` files) and
> tests that run on the host, on Zephyr's `native_sim` and on an emulated
> Cortex-M3. It is not certified for any safety use.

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
configuration and run the tests on your machine. They include a check that
the CDR bytes Core produces are identical to those of
[rosbags](https://gitlab.com/ternaris/rosbags), an independent ROS 2
implementation. Board presets (for example ESP32-S3) come in Phase 1.

Core always builds as it must on a microcontroller: C++17, no exceptions, no
RTTI, warnings as errors. Code that passes the host build therefore fits
Nano too.

To change options interactively, run `cmake --build --preset edge-host
--target menuconfig` in a terminal.

## Messages

Message types are written in ROS 2 `.msg` syntax under `msgs/` and turned into
C++ by `scripts/msggen/msggen.py` at build time. Each type gets a struct and
CDR `encode()`/`decode()` functions that match ROS 2's wire format, so ROS 2
nodes can read them. On Nano and Space, strings and sequences have fixed
capacities and never allocate.

```cpp
airoxr_msgs::msg::ActionRecord rec;
std::uint8_t buf[256];
auto size = airoxr::serialize(rec, buf, sizeof(buf));   // Result<size_t, CdrError>
```

## Zephyr

Core is also a Zephyr module (`zephyr/module.yml`): add this repository to a
west manifest or to `EXTRA_ZEPHYR_MODULES` and set `CONFIG_AIROXR=y`. To run
Core's tests under Zephyr on `native_sim` and an emulated Cortex-M3 (QEMU):

```sh
scripts/zephyr-setup.sh --sdk   # Zephyr v4.5.0 workspace in ~/.cache, SDK in ~/zephyr-sdk-*
scripts/zephyr-test.sh          # twister on native_sim/native/64 and qemu_cortex_m3
```

The setup needs no root access. The workspace and SDK take about 3 GB of disk
(2 GB of it the SDK).

## Lint

```sh
pip install -r requirements-lint.txt
scripts/lint.sh                 # clang-format and clang-tidy; build edge-host first
```

The rules are in [docs/coding-guideline.md](docs/coding-guideline.md).

## Layout

| Path | What it holds |
| --- | --- |
| `Kconfig`, `Kconfig.airoxr`, `configs/` | Feature options and one defconfig per variant |
| `core/` | Core: `Result<T,E>`, the broker's decision rule, CDR, fixed-capacity containers |
| `msgs/` | Message definitions in ROS 2 `.msg` syntax |
| `tests/` | Unit tests (CTest on the host, ztest on Zephyr), test messages, rosbags cross-check |
| `zephyr/` | Zephyr module files |
| `cmake/`, `scripts/` | Build helpers: Kconfig, message generator, Zephyr setup and tests, lint |
| `docs/` | Design study, decision records, coding guideline |

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md). To report a vulnerability, see
[SECURITY.md](SECURITY.md); please do not open a public issue for it.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
