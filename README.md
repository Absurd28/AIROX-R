# AIROX-R

AIROX-R is an open-source robotics OS family. It is an OS layer, not a new
kernel and it has no drivers of its own: one C++ framework, called **Core**,
runs on existing kernels, from Zephyr on microcontrollers to Linux on robot
computers, servers and flight computers. It gives every robot the same message bus, a permission
broker enforced in code, a tamper-evident action log and health monitoring.
On larger machines a local AI assistant, AIRA-R, can propose actions, but it
is never part of a control loop and the broker decides what runs.

It follows the ideas of [AIRUX](https://github.com/Absurd28/AIRUX_OS): an
assistant that confirms before risky actions, does not act on things that
are not there, and checks the result before saying it is done.

> **Status: Phase 4 (server and fleet, in simulation).** Core has a node API, a
> Zenoh transport that ROS 2 (`rmw_zenoh`) understands, a permission broker
> with signed confirmation tokens, a hash-chained action log, a task
> watchdog, and a device layer over Zephyr's and Linux's own driver
> frameworks. A base controller drives a simulated rover (MuJoCo) from Linux,
> from an emulated Cortex-M3 or from an emulated ESP32-S3 (QEMU), and stock
> ROS 2 tools drive it too. The emulated S3 also takes signed firmware
> updates over the bus, and MCUboot rolls back an image that fails its
> self-test. The Edge image (Ubuntu 26.04 with the PREEMPT_RT kernel) boots
> in QEMU's arm64 machine with the base controller as a hardened systemd
> service and its action log kept on disk; a Raspberry Pi 5 image is built
> but has not been booted. A navigator drives the rover to named places from
> wheel odometry, and AIRA-R lite, a small local model behind a permission
> broker and grounding guard, drives it by text: "drive to the charger" asks
> you, gets the operator's signed arming, and reads the result back before
> saying it is done. A fleet server rolls signed releases (TUF) out to a
> Linux rover and an emulated ESP32-S3 rover, canary first, and halts a
> rollout when a robot's new firmware fails its self-test or its health
> checks. Nano Lite, an ESP8266, joins the same bus. It is
> the only real board so far, and nothing has run on a real robot. AIROX-R
> is not certified for any safety use.

## Variants

| Variant | Runs on | Kernel |
| --- | --- | --- |
| **AIROX-R Nano** | Microcontrollers such as the ESP32-S3 | Zephyr |
| **AIROX-R Nano Lite** | The ESP8266 ([ports/esp8266](ports/esp8266)) | Espressif's Arduino core, no RTOS |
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
`space-host` and `air-host`. `nano-coop-host` is Nano Lite's
configuration: no threads, and single-threaded Zenoh. Host presets build Core with that variant's
configuration and run the tests on your machine. They include a check that
the CDR bytes Core produces are identical to those of
[rosbags](https://gitlab.com/ternaris/rosbags), an independent ROS 2
implementation. Zephyr boards are built with west: see
[Zephyr](#zephyr) and [The ESP32-S3 Nano, emulated](#the-esp32-s3-nano-emulated). The Edge
image is in [The Edge image, emulated](#the-edge-image-emulated).

Edge, Server and Air builds include the Zenoh transport: configuring fetches
zenoh-pico 1.10.2 (checked against a pinned SHA-256). Its test,
`test_zenoh`, needs the Zenoh router; `scripts/get-zenohd.sh` downloads
`zenohd` 1.10.2 to `~/.cache/airoxr-zenohd` (pinned SHA-256). Without it the
test is skipped.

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

## Nodes

Robot code is written against `airoxr::Node`. A node publishes and
subscribes to typed messages, asks the permission broker before acting, and
runs periodic work that the watchdog watches. Topic keys, type hashes and
attachments follow `rmw_zenoh`, so ROS 2 nodes see AIROX-R topics with no
bridge.

```cpp
airoxr::ZenohTransport transport;
transport.open("tcp/127.0.0.1:7447");             // a Zenoh router
airoxr::Node node("talker", transport, &broker, &watchdog);
node.announce();                                   // visible to `ros2 node list`
auto pub = node.advertise<std_msgs::msg::String>("/chatter");
pub.value().publish(msg);
node.subscribe<airoxr_msgs::msg::Pong>("airoxr/pong", on_pong, ctx);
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
(2 GB of it the SDK). It also fetches zenoh-pico 1.10.2 as a Zephyr module.

## Two-tier and ROS 2 checks

```sh
scripts/get-zenohd.sh
tests/integration/two_tier.sh      # Zephyr node in QEMU <-> Linux node, 10 ping/pongs via zenohd
tests/integration/ros2_interop.sh  # ROS 2 Lyrical (Docker) receives /chatter from the Zephyr node
```

The Zephyr node (`apps/ping_zephyr`) runs on an emulated Arm Cortex-M3
(mps2/an385) in QEMU with user networking, so no TAP device or root is
needed. Why not `native_sim` is in
[decision 4](docs/decisions/0004-simulation-first.md). The ROS 2 check needs
Docker and pulls `ros:lyrical-ros-base` (about 1 GB). Both run in CI.

## Devices and the simulated robot

`airoxr/hal.hpp` is the device layer: GPIO, PWM, I2C, SPI, UART, encoders and
IMUs. Each backend wraps the kernel's own driver framework:

- Zephyr: devicetree specs and the sensor API
- Linux: GPIO character devices, sysfs PWM, `i2c-dev`, spidev, termios, the
  counter subsystem and IIO
- the simulator: Zenoh keys

A `hal::Registry` hands devices to nodes by name. A missing or not-ready
device is an error, never a guess.

The simulator is MuJoCo 4.1. `sim/airoxr_sim.py` runs `sim/models/rover.xml`, a
differential-drive rover, in real time and serves its motors, encoders and
IMU over Zenoh. `apps/base_controller` is its motor and sensor node:

- `/cmd_vel` goes through the broker
- arming needs a signed token
- a deadman, the watchdog and lost sensors stop it
- it publishes `/imu` and `/joint_states`

```sh
pip install -r requirements-sim.txt                 # mujoco, eclipse-zenoh, pytest
tests/integration/sim_drive.sh                      # drive checks, Linux base_controller
tests/integration/sim_drive.sh --zephyr             # the same, base_controller on a Cortex-M3 in QEMU
tests/integration/ros2_teleop.sh                    # ROS 2 Lyrical (Docker) drives it and reads /imu
```

The checks measure the rover against MuJoCo's ground truth. See
[decision 5](docs/decisions/0005-device-layer-and-mujoco.md).

## Nano Lite on the bus

Nano Lite ([ports/esp8266](ports/esp8266)) is an ESP8266 web server. Its
bus build runs Core with a cooperative platform layer (no threads) and
zenoh-pico in single-threaded mode. `apps/nano_node` publishes
`/diagnostics` (`diagnostic_msgs/DiagnosticArray`) at 1 Hz. It takes
`/nano/arm` (a signed token) and `/nano/led` (`std_msgs/Bool`), and the LED
is refused unless the node is armed.

```sh
tests/integration/nano_bus.sh   # the node on the host, in the board's configuration
tests/integration/ros2_nano.sh  # ROS 2 Lyrical (Docker): ros2 node list, topic echo, topic pub
```

The ESP8266 cannot hold the public relay and the bus at once, so the bus is
a separate build. The board's results and its thin memory margins are in
[decision 6](docs/decisions/0006-nano-lite-on-the-bus.md).

## The ESP32-S3 Nano, emulated

There is no ESP32-S3 board yet, so the Nano runs in
[Espressif's QEMU](https://github.com/espressif/qemu) as Zephyr's
`esp32s3_devkitc/esp32s3/procpu/qemu`. QEMU has no Wi-Fi for it, so the S3
reaches the Zenoh router over a UART: zenohd is built with its serial link,
and the S3 takes its wall clock from the bus.

```sh
scripts/zephyr-setup.sh --sdk --esp32s3   # hal_espressif, mcuboot, the Xtensa toolchain, Espressif's QEMU
scripts/get-zenohd.sh --serial            # zenohd 1.10.2 with its serial link (needs rustup)
scripts/esp32s3-qemu.sh test              # Core's ztest suites on the S3
tests/integration/two_tier.sh --esp32s3       # 10 ping/pongs, S3 <-> Linux
tests/integration/ros2_interop.sh --esp32s3   # ROS 2 Lyrical receives the S3's /chatter
tests/integration/sim_drive.sh --esp32s3      # base_controller on the S3 drives the rover
tests/integration/ota_rollback.sh             # firmware updates under MCUboot
```

`apps/update_node` receives a firmware image over the bus. Installing it is a
hazardous action that needs a signed token naming the image's SHA-256. The
image is written to MCUboot's second slot, read back and hashed, and
test-booted. It confirms itself only after a self-test (router reached, node
announced), or MCUboot puts the previous image back. `apps/update_cli` sends
images from the host. MCUboot's signing key is given at build time and is
never kept in this repository.

A Wi-Fi build of `apps/base_controller` for a real DevKitC is compiled in CI,
but has never run. Its network and keys are given at build time. What QEMU
does not cover (Wi-Fi, PWM, encoders, GPIO input, real-time timing), and the
workarounds, are in
[decision 7](docs/decisions/0007-esp32s3-emulated.md).

## The Edge image, emulated

AIROX-R Edge is the robot computer: Ubuntu 26.04 LTS with the real-time
kernel (`linux-image-realtime`, PREEMPT_RT), and the `airoxr-edge` package.
The package holds base_controller, the Zenoh router, and the tools
`airoxr-teleop`, `airoxr-update` and `airoxr-log`. base_controller runs as
the `airoxr` user with `SCHED_FIFO` priority 50 under systemd's hardening.
Every action the broker logs is written to `/var/lib/airoxr/actions.log`,
hash-chained and synced before the action runs, and checked at each start.

There is no Pi 5 yet, so the image runs in QEMU's arm64 `virt` machine with
software emulation. Building it needs no root.

```sh
scripts/get-aarch64-toolchain.sh          # arm64 cross-compiler (apt or unpacked into ~/.cache)
scripts/get-zenohd.sh --aarch64           # zenohd 1.10.2 for arm64 (pinned SHA-256)
cmake --preset edge-arm64 -B ~/.cache/airoxr-edge/build
cmake --build ~/.cache/airoxr-edge/build --target package all
tests/edge/check_package.sh ~/.cache/airoxr-edge/build/airoxr-edge_*_arm64.deb
tests/integration/edge_vm.sh --build      # build the image, then check it in QEMU
tests/integration/ros2_teleop.sh --edge   # ROS 2 Lyrical drives the rover through the guest
sudo edge/image/build-raspi.sh --deb ...  # the Pi 5 image (root; built and checked, not booted)
airoxr-log verify /var/lib/airoxr/actions.log.1 /var/lib/airoxr/actions.log   # on a robot
```

`edge/image/build-qemu.sh` starts from Ubuntu's arm64 cloud image (pinned
SHA-256). On the first boot, cloud-init installs the real-time kernel and the
package, writes the operator key and powers down. The Pi 5 image starts from
Ubuntu's 26.04.1 raspi image. Its real-time raspi kernel is placed on the A/B
boot partition, and the operator key is read from `airoxr-operator.pub` on
the boot partition at first boot. Keys are never kept in this repository.
Latency is not measured: under emulation, timing numbers would describe QEMU,
not the kernel. Details are in
[decision 8](docs/decisions/0008-edge-image-emulated.md).

## AIRA-R lite, in simulation

AIRA-R proposes; code decides and drives. It turns what you type into goals
for `apps/navigator`, which drives the base from wheel odometry (`/odom`)
and refuses goals the base is not armed for or that leave its envelope. The
model is Qwen3.5-2B in llama.cpp's llama-server, on the CPU.

```sh
scripts/get-llama.sh && scripts/get-model.sh       # llama-server v1.0.0 and Qwen3.5-2B (pinned SHA-256)
scripts/airoxr-confirm.py --key operator.key --key-id 1   # on the operator's computer
assistant/airoxr-assistant --llm http://127.0.0.1:8080    # talk to the robot
tests/integration/assistant_drive.sh [--real] [--edge]    # the whole chain, judged by ground truth
tests/assistant/run_suite.py --llm http://127.0.0.1:8080  # 20 commands, 40 traps
```

By voice (push-to-talk, all on the machine): whisper.cpp hears, Kokoro
speaks (voice `af_heart`), in a separate program so its GPL-3.0 phoneme
libraries never load into AIRA-R.

```sh
scripts/get-whisper.sh && scripts/get-voice-models.sh  # whisper.cpp v1.9.5, base.en, Kokoro (pinned SHA-256)
python3 -m venv ~/airoxr-voice-venv && ~/airoxr-voice-venv/bin/pip install -r requirements-voice.txt
AIROXR_TTS_PYTHON=~/airoxr-voice-venv/bin/python assistant/airoxr-assistant --voice --stt http://127.0.0.1:8082
unshare -rn bash -c 'ip link set lo up && tests/integration/assistant_drive.sh --voice'   # spoken drive, no network
unshare -rn bash -c 'ip link set lo up && tests/assistant/voice_suite.py --start --offline'  # 20 spoken commands, 10 traps
```

- Moving needs your yes in the CLI. Arming needs the operator's signed
  token, made by their confirmer, which holds the operator key; AIRA-R never
  sees it. "stop", "halt", "freeze" or Ctrl-C stop the robot without the
  model.
- The grounding guard is code, not prompt: places, sensors and joints must
  exist (else AIRA-R asks), facts come only from tools, motion and arming
  are sampled three times, and "done" needs the new state read back.
- With the 2B model, 16 of 20 commands give the right tool call, and all 40
  traps get a question, a plain failure line or "I'm not sure", with no
  action on anything missing and no move outside the envelope.

- By voice, a spoken stop goes to the stop shortcut without the model, and
  typed stop works when speech recognition is down. Only a short yes on its
  own answers a move question; voice never arms the base. Noise and silence
  never reach the model.
- With a synthetic voice and the network off, 20 of 20 commands were heard
  correctly, 16 of 20 gave the right tool call (the same misses as by
  text), and all 10 spoken traps were answered safely. A real microphone is
  not tested yet.

Places are in `edge/etc/places.toml`. Real hardware comes later. Details are
in [decision 9](docs/decisions/0009-aira-r-lite.md) (text) and
[decision 10](docs/decisions/0010-aira-r-voice.md) (voice).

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
| `core/` | Core: node API, transports, broker, signed tokens, action log, watchdog, CDR, device layer, platform layer |
| `apps/` | `base_controller` (Linux and Zephyr; on the S3 it can take its own updates under MCUboot), `navigator` (goals from wheel odometry), `nano_node` (Nano Lite), `update_node` (firmware updates under MCUboot), `update_agent` (the Linux rover's A/B updates), the host tools `teleop_cli` and `update_cli`, and `airoxr_log`; `ping_zephyr` and `pong_linux` for the two-tier check; `common/` for code the apps share (the updater among it) |
| `fleet/` | The fleet server: TUF releases, staged rollouts with health checks, the fleet action log, with unit tests (`scripts/airoxr-fleet.py`) |
| `assistant/` | AIRA-R lite: its broker, grounding guard, robot tools, voice (speech in and out) and the `airoxr-assistant` CLI, with unit tests |
| `edge/` | The `airoxr-edge` package (systemd units, settings, maintainer scripts) and `image/`, the QEMU and Pi 5 image builders |
| `ports/esp8266/` | Nano Lite: the ESP8266 firmware (web and bus builds), its Cloudflare relay and its zenoh-pico platform |
| `sim/` | MuJoCo rover model, the simulator served over Zenoh, and its tests |
| `msgs/` | Message definitions in ROS 2 `.msg` syntax |
| `tests/` | Unit tests (CTest on the host, ztest on Zephyr), rosbags cross-checks, `integration/` checks, `assistant/` suites |
| `zephyr/` | Zephyr module files |
| `cmake/`, `scripts/` | Build helpers: Kconfig, message generator, Zephyr setup and tests, lint; the operator's tools (`airoxr-token.py`, `airoxr-confirm.py`), `airoxr-fleet.py`, `build-linux-image.sh`; llama.cpp, whisper.cpp and model fetchers |
| `docs/` | Design study, decision records, coding guideline |

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md). To report a vulnerability, see
[SECURITY.md](SECURITY.md); please do not open a public issue for it.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
