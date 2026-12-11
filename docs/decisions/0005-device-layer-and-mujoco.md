# 5. A device layer that wraps each kernel's drivers, and MuJoCo for the simulated robot

- Status: accepted
- Date: 2026-12-11

## Context

After Phase 1, Core could pass messages, decide actions and watch tasks, but
nothing touched hardware. The next block of work needs:

- a device layer for GPIO, PWM, I2C, SPI, UART, encoders and IMUs;
- motor and sensor nodes that act through the broker and the watchdog;
- a simulated robot, so the whole path can be checked on every push before
  any board exists.

AIROX-R writes no kernels and no drivers. Both kernels already have driver
frameworks: Zephyr's devicetree APIs and sensor API, and Linux's character
devices, sysfs and IIO.

## Decision

- **The device layer (`airoxr/hal.hpp`) is a set of small interfaces**:
  `GpioPin`, `PwmChannel`, `I2cBus`, `SpiDevice`, `Uart`, `Encoder` and
  `Imu`. Each backend only wraps a kernel's own framework:
  - **Zephyr** (`hal_zephyr.hpp`): the `*_dt_spec` APIs, plus the sensor API
    for encoders and IMUs.
  - **Linux** (`hal_linux.hpp`): GPIO character-device v2 ioctls, sysfs PWM,
    `I2C_RDWR`, spidev, termios, the counter subsystem and IIO sysfs. It needs
    no libgpiod.
  - **Simulator** (`hal_sim.hpp`): each device is a Zenoh key served by the
    simulator. It uses only Core's `Transport`, so it works on both kernels.
- **`hal::Registry` is the entity check.** A node asks for a device by name.
  A device that is missing, of the wrong kind or not ready is an error, and
  the node refuses to start and logs why. A simulated sensor is ready only
  while its samples are fresh.
- **Simulator: MuJoCo 4.1, not Gazebo.**
  - MuJoCo installs with pip and needs no root.
  - It runs headless in CI.
  - Its Python bindings step the physics, and `eclipse-zenoh` puts the
    devices on the bus.
  - Gazebo needs apt and a much larger install.
- **The reference robot is a differential-drive rover** (`sim/models/rover.xml`).
  - Two DC-motor wheels, each driven by an H-bridge (two PWM inputs).
  - Wheel encoders, a caster and an IMU.
  - It matches the design's microcontroller-plus-computer robot.
- **`apps/base_controller` is the motor and sensor node.**
  - It is written against Core only, and builds for Linux and for Zephyr.
  - Every `/cmd_vel` goes through the broker as an actuation. Arming is a
    configure action that needs a signed token.
  - A deadman, the task watchdog and lost-sensor handling each stop the
    wheels.
- **A Zephyr node sets its wall clock over SNTP**, because token expiry is
  wall-clock time and Zephyr's clock starts at 0. In the simulation, the test
  runs a small SNTP server on the host. A robot would use a real NTP server.

## Consequences

- **The same base controller drives the simulated rover from Linux and from a
  Cortex-M3 in QEMU.** A stock ROS 2 Lyrical `ros2 topic pub /cmd_vel` drives
  it with no bridge. CI checks:
  - refusals: disarmed, and outside the speed envelope
  - distance against MuJoCo's ground truth
  - turning
  - the deadman
  - a watchdog trip
- **The Linux GPIO, I2C and SPI backends are not exercised at runtime yet.**
  WSL has no such devices, and loading gpio-sim needs root. Their request
  builders are unit-tested, and the runtime test waits for a Raspberry Pi.
  - The Zephyr backends run against Zephyr's emulators on `native_sim`.
  - PWM, UART, counter and IIO run against a pseudo-terminal and fake sysfs
    trees.
- **The controller is open-loop feedforward plus a small proportional term.**
  It is enough to drive the rover within the check's tolerances. A tuned
  speed loop, odometry (`nav_msgs/Odometry`) and navigation are later work.
- **SNTP time is unauthenticated.** Someone on the network could shift a
  node's clock. The damage is limited: a token still has to be signed by a
  trusted key, and its nonce is accepted only once. But a shifted clock could
  stretch a token's lifetime. Authenticated time (NTS) or a time source
  inside the trust boundary is needed before real deployment.
- **CI's host GCC 13 cannot compile `<stdlib.h>` after Zephyr's toolchain
  header** (`__unused`), on `native_sim`. Core's `pal.hpp` therefore includes
  it before `<zephyr/kernel.h>`.
