# 8. The Edge image, emulated: Ubuntu 26.04 with PREEMPT_RT, one package, and the action log on disk

- Status: accepted
- Date: 2026-12-12

## Context

The design's robot computer, AIROX-R Edge, is a Raspberry Pi 5 class board
running Linux with a real-time kernel, Core, the base controller and a Zenoh
router. Until Phase 2d, base_controller ran on Linux only as a host program
started by the tests. Nothing was installed on a disk, nothing started at boot,
and the action log was lost at every restart.

There is no Pi 5 for this phase, so it runs in an emulator. That limits what
it can show:

- **QEMU has no Pi 5 machine.** Its `virt` machine runs arm64 Ubuntu under
  UEFI. A Pi image can be built but not booted.
- **No KVM for arm64 on x86.** QEMU emulates the CPU in software (TCG), about
  much slower than the hardware and with irregular timing.
- **WSL has no root without a password.** Local steps must run without sudo.
  The Pi image, which needs a loop mount, is built only in CI.

## Decision

- **Ubuntu 26.04 LTS as the base.**
  - Its main archive has `linux-image-realtime` (7.0, PREEMPT_RT) for the
    generic arm64 kernel and `linux-image-raspi-realtime` for the Pi, free
    for everyone.
  - The images are Ubuntu's official ones, pinned and checked against
    SHA-256s from Ubuntu's signed SHA256SUMS
    (`edge/image/common.sh`).
- **One package, `airoxr-edge`** (arm64, CPack, `edge/`).
  - base_controller, airoxr-teleop, airoxr-update (Edge updates a Nano over
    the bus), airoxr-log, and zenohd 1.10.2 for aarch64 (pinned SHA-256).
  - `airoxr-zenohd.service`: the robot's router. Core's nodes and ROS 2
    (rmw_zenoh) both use it.
  - `airoxr-base-controller.service`: runs as the system user `airoxr`, not
    root, with `SCHED_FIFO` priority 50 and systemd's hardening
    (NoNewPrivileges, ProtectSystem=strict, a state directory).
  - The settings live in `/etc/airoxr/edge.env` (a conffile, readable only by
    root and `airoxr`). The operator key is written when the image is made,
    never in the repository. With no key, the base cannot be armed.
- **The arm64 build is rootless.** `scripts/get-aarch64-toolchain.sh` uses an
  installed cross-compiler or unpacks Debian 13's into `~/.cache` with
  `apt-get download` and `dpkg-deb -x`. The preset `edge-arm64` builds
  against it with a sysroot.
- **The QEMU image** (`edge/image/build-qemu.sh`, rootless).
  - First boot of the cloud image in QEMU `virt`, with a cloud-init seed
    served over HTTP through QEMU's SMBIOS serial. cloud-init installs the
    real-time kernel and the package, makes the real-time kernel GRUB's
    default, turns itself off and powers down.
  - The CPU is a Cortex-A76, the Pi 5's core. This QEMU's UEFI firmware did
    not get past its banner in 5 minutes with `-cpu max`.
  - The firmware runs from pflash, with a variable store per disk.
  - Under emulation udev took longer than systemd's 90 s device timeout to
    name the disk's partitions. `/boot` and `/boot/efi` failed to mount and
    the first boot stopped in emergency mode, before cloud-init could
    provision anything. Before the first boot, the build writes a systemd
    drop-in (`DefaultDeviceTimeoutSec=600`) into a copy of the cloud image
    with `debugfs`, which needs no root. Only the emulated image has it.
- **The action log on disk** (`FileActionSink`, `airoxr/action_log_file.hpp`).
  - Every entry the broker logs is appended to
    `/var/lib/airoxr/actions.log`, hash-chained exactly as Core's in-memory
    log, and on disk (`fdatasync`) before the broker acts. If it cannot be
    written, the broker refuses the action, as it already did for a log
    failure.
  - Frames are a 4-byte length and the entry's CDR encoding. At start the
    file is read and checked: each entry must decode, re-encode to the same
    bytes, link to the one before and carry its own correct hash. A frame
    cut off at the end (power lost mid-write) is removed. Anything else
    stops the start; the file is left as it is.
  - Past 64 MiB the file becomes `actions.log.1` and a new one continues the
    chain.
  - `airoxr-log verify|show` checks and prints the files.
  - A hash chain shows changes and removals in the middle. It cannot show
    that the newest entries were cut off the end; that needs the last hash
    kept somewhere else (later work).
- **The Pi 5 image** (`edge/image/build-raspi.sh`, root, CI only).
  - Ubuntu 26.04.1's preinstalled raspi image (pinned SHA-256), with the
    real-time raspi kernel and the package installed in a qemu-user chroot.
    The standard raspi kernel is removed.
  - Ubuntu's Pi boot partition now has an A/B layout (`piboot-try`). A new
    kernel goes into `new/`, is tried once at the next boot, and then
    becomes `current/`. Its kernel hook skips itself in a chroot, so the
    build runs `flash-kernel` forced, with the Pi 5's model name. The image
    has never booted, so the build then makes `new/` the `current/`
    directly, as piboot does after a good boot.
  - A first-boot service copies the operator key from
    `airoxr-operator.pub` on the boot partition into `edge.env`.
  - It is built and checked in CI, then discarded. A 1.5 GB artifact on
    every run would use paid storage.

## Results

In CI (GitHub's x86 runners, no KVM), the first boot that provisions the
image took 20 to 81 minutes, and a later boot reached SSH in 1.5 to 3.5
minutes. In the guest, the kernel was `7.0.0-44-realtime` with PREEMPT_RT
and `/sys/kernel/realtime` was 1. Both services were active, and
base_controller ran as `airoxr` with `SCHED_FIFO` 50. Core's 20 unit test
programs, cross-built for arm64, passed. All 7 simulated drive checks
passed, and ROS 2 Lyrical drove the rover 0.72 m through the guest. The
action log reloaded 135 entries after a restart and was intact after a
reboot. A copy with one changed byte was reported broken at entry 68.

On the slowest runner (the provisioning boot took 81 minutes), the control
loop in the guest missed its deadline during the drive. The watchdog tripped
and disarmed the base, as designed, and the next drive check failed. Under
emulation that says nothing about the real-time kernel; it does show that
the drive checks depend on how fast the emulator runs.

## Consequences

- base_controller on an Edge install starts at boot, restarts on failure,
  and keeps its log across restarts and reboots.
- Core's unit tests run on arm64 in the guest as well as on the host.
- **Latency and jitter are not measured.** Under software emulation,
  cyclictest numbers would describe QEMU, not the kernel. They wait for a
  real board.
- The Pi image is not booted by anything here. Its kernel, boot partition,
  package and first-boot settings are checked in the image's files only.
- The Linux GPIO and PWM backends stay unit-tested only; in the guest,
  base_controller drives the simulator over Zenoh.
- No real-time tuning (isolated CPUs, IRQ affinity) yet. No apt repository
  or signed package publishing. Edge updates are Phase 4.
