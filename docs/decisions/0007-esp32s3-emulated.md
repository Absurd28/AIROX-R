# 7. The ESP32-S3 Nano, emulated: Zenoh over a UART, time over the bus, and MCUboot updates

- Status: accepted
- Date: 2026-12-12

## Context

The design names the ESP32-S3 as the first AIROX-R Nano board: Core on
Zephyr on a microcontroller with Wi-Fi. There is no board yet, so Phase 2c
runs it in an emulator. The aim is that the roadmap's node checks, the motor
controller and firmware updates with rollback all pass on the S3's own
instruction set and Zephyr port, in CI, before any board exists.

What the emulator offers decides the shape of the work:

- **Espressif's QEMU** (`esp-develop-9.2.2-20261109`) runs Zephyr v4.5.0's
  `esp32s3_devkitc/esp32s3/procpu/qemu` target. It emulates the UARTs,
  timers, flash and RNG. It does not emulate Wi-Fi, PWM (LEDC), the pulse
  counter or application GPIO.
- **No network.** QEMU has an emulated Ethernet card, but Zephyr has no
  driver for it, and AIROX-R writes no drivers ([decision 1](0001-no-new-kernel.md)).
- **No SNTP**, so no wall clock, and signed tokens expire by wall-clock time.

## Decision

- **Zenoh over a UART.**
  - The emulated S3 reaches the router over UART1, which QEMU connects to a
    host pty. UART0 stays the console.
  - The prebuilt zenohd 1.10.2 has no serial link, so
    `scripts/get-zenohd.sh --serial` builds it from the release's source
    (pinned SHA-256) with `transport_serial`.
  - The router listens on TCP for Linux and ROS 2, and on the pty for the S3.
    Core's transport only needs the locator, `serial/uart@60010000#baudrate=921600`.
- **921600 baud.** QEMU paces the bytes it delivers to the programmed baud
  rate. At 115200 (about 11 KB/s), the simulator's 300 samples a second
  queued up for seconds.
- **Time over the bus** (`CONFIG_AIROXR_APP_BUS_TIME`, `apps/common/time_sync`).
  - A Zephyr node with no IP link sets its wall clock from the first
    `builtin_interfaces/Time` sample on the key `airoxr/time`.
  - `tests/integration/bus_time.py` publishes the host's clock there.
  - It is not authenticated, like SNTP ([decision 5](0005-device-layer-and-mujoco.md)).
    A token still needs a trusted signature and an unused nonce.
- **The QEMU builds set `CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC=40000000`.**
  - This QEMU clocks the S3's cycle counter, Zephyr's kernel timer, at
    40 MHz (`core-esp32s3.c`), and ignores the clock tree. The devicetree
    says 240 MHz.
  - Without this, Zephyr's time ran at a sixth of real time: a 50 Hz control
    loop ran at 8 Hz, and a 0.5 s deadman took 3 s.
  - Only the `..._qemu` board files set it; a real board keeps 240 MHz.
- **Core opens zenoh-pico at the lowest application priority on Zephyr.**
  - zenoh-pico's Zephyr serial read busy-polls the UART without yielding, and
    its executor thread inherits the priority of the thread that opens the
    session.
  - Opened from `main` (priority 0), it starved Core's control loop and
    watchdog. Core now lowers the calling thread around `z_open` and
    restores it after.
- **Core drains a serial locator's UART before connecting.**
  - After a restart, the router's keep-alives for the old session wait in
    the UART's receive buffer. zenoh-pico's serial handshake read them in
    place of the router's reply and failed, on every retry.
  - Core now reads and drops bytes until the line has been quiet for 50 ms.
    After an update restart it dropped 376.
- **Firmware updates under MCUboot** (`apps/update_node`, `apps/update_cli`).
  - MCUboot via sysbuild, swap-using-move, Ed25519 signatures (MCUboot's own
    code; RSA would need the mbedtls module).
  - The signing key is given at build time and never lives in the
    repository. The checks make their own keys for each run.
  - Installing is the hazardous action `update/install`, whose target is the
    image's SHA-256. The broker refuses it, and logs the refusal, without a
    signed token for exactly that image.
  - The image arrives in acknowledged chunks on `/update/chunk`. It is read
    back from flash and hashed before MCUboot is asked for a test boot.
  - A new image confirms itself only after a self-test: the router is
    reached, the node is announced, and `/update/status` is published.
    Otherwise it restarts unconfirmed, and MCUboot puts the previous image
    back.
- **The physical arm input is off in the QEMU update build.**
  - The Nano variant requires an arm input for hazardous actions, and QEMU
    has no GPIO input to act as one.
  - The emulated build sets `CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM=n`, so it
    needs a signed token only. A real Nano keeps it on, with the button
    named by the devicetree alias `airoxr-arm`. With no such alias, nothing
    can be installed.
- **The motor controller runs on the S3** against the MuJoCo rover, through
  the simulator's device layer over the bus. The real PWM and encoder
  backends compile but cannot run in QEMU.
- **GPIO read-back is compile-only.** This QEMU's GPIO model ignores outputs
  and reads inputs as 0. `tests/zephyr/gpio_board` skips itself in QEMU and
  builds for the real DevKitC. On the way, a Core bug was fixed: on ESP32,
  an output pin read back 0 unless its input was enabled too.
- **Wi-Fi is a compile-only build.**
  - `apps/base_controller` has a board file for the real DevKitC with Wi-Fi.
    `apps/common/wifi_up` joins the network stored by Zephyr's Wi-Fi
    credentials library, and waits for a DHCP address.
  - The network, router, SNTP server and operator key are given at build
    time.
  - CI compiles it with `CONFIG_BUILD_ONLY_NO_BLOBS`. Zephyr's Wi-Fi build
    otherwise needs every hal_espressif binary blob, for all Espressif
    chips, and an image built without them cannot run.

## Consequences

- **The checks pass in QEMU, locally and in CI:**
  - Core's ztest suites, with standard and fixed-size containers, 15 of 15
    each.
  - Two-tier: 10 typed ping/pongs between the S3 and a Linux node.
  - Stock ROS 2 Lyrical receives the S3's `/chatter`, with no bridge.
  - The simulated drive (`sim_drive.sh --esp32s3`), 7 of 7:
    - a command refused while disarmed
    - arming by a signed token
    - a 5 m/s command refused
    - a 0.73 m drive
    - the deadman
    - a turn
    - a starved loop tripping the watchdog
  - Updates (`ota_rollback.sh`):
    - An install without a token is refused and logged.
    - A good image (338 KB, about 19 s over the UART) installs, confirms
      itself and survives a power cycle.
    - An image whose self-test fails is reverted by MCUboot.
    - An image signed with another key is refused by MCUboot.
- **Restarts in the update check are power cycles.**
  - This QEMU does not boot an app whose flash layout differs from the one
    that ran before, after any reset inside one QEMU process: the chip's
    own, or QEMU's `system_reset`. It stops after MCUboot jumps to the app.
  - A fresh QEMU process boots the same flash file. So the check powers the
    board off when it announces a restart, before its own reset, and on
    again. MCUboot still makes every swap, revert and refusal itself.
  - Whether a real S3 restarts cleanly into a new layout is not tested.
- **An unconfirmed image that hangs is not reverted until something restarts
  the chip.** A real board should run a hardware watchdog that a test boot
  does not feed. The emulated check has none.
- **zenoh-pico 1.10.2 on Zephyr has rough edges**, worked around and not
  patched:
  - It does not build with the serial link alone, so the S3 builds keep the
    IP stack and the TCP link too.
  - Its serial read never times out. If its single INIT frame is lost (QEMU
    drops UART output until it notices the pty is open), the node hangs.
    The checks start the router on the pty first, and the board after.
- **Emulation is not hardware.**
  - No Wi-Fi, PWM, encoders or GPIO input were exercised, and QEMU's timing
    is not real time.
  - The Wi-Fi image has never run. At link time it uses 88% of the S3's
    internal DRAM, before Wi-Fi's own run-time heap.
  - None of this is certified for any safety use.
- **Downloads** go to the developer's home directory, never system-wide, and
  CI fetches and caches the same:
  - Espressif's QEMU (16 MB)
  - the Xtensa toolchain
  - the hal_espressif and mcuboot modules
  - mbedtls and tf-psa-crypto, which the ESP32 Wi-Fi driver needs
  - zenohd's source and a Rust toolchain
  - locally, the S3's 9 Wi-Fi blobs (5 MB, Apache-2.0)
- **Worth reporting upstream:**
  - Zephyr's S3 QEMU target assumes 240 MHz where this QEMU counts 40 MHz.
  - This QEMU does not boot a different flash layout after a reset.
