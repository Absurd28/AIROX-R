# 11. Server and fleet, in simulation: the server coordinates, robots decide

- Status: accepted
- Date: 2026-12-13

## Context

The roadmap's Phase 4 is the server and fleet: a fleet manager, an update
server with staged rollout and TUF metadata, a Zenoh router, a fleet action
log and swarm task allocation. Its check: "two robots updated in a staged
rollout; one rollout halted automatically on failed health checks".

Aryan chose a fleet of two simulated rovers: one with its base on Linux,
one on the emulated ESP32-S3, which already takes MCUboot updates over the
bus with rollback (decision 7). There is no real robot yet, so "one real"
waits for hardware.

## Decision

- **The server never holds a key that can change a robot.** The operator
  key stays in the operator's confirmer, and the firmware signing key stays
  with whoever builds images. Each install carries a token the confirmer
  signed for `update/install` on exactly that image's SHA-256. A robot's
  broker refuses an install without one (and logs it). On the S3, MCUboot
  also refuses an image its key did not sign.
- **The confirmer signs only the release's images.** `airoxr-confirm.py
  --allow update/install --target <SHA-256> ...` refuses anything else,
  however often it is asked. The operator answers each request.
- **Releases are a TUF repository** (python-tuf 7.0.1). It holds one image
  per kind of robot (`linux`, `nano`) per version, with the version in each
  target's custom metadata. The fleet server keeps a pinned root and its
  trusted metadata, and verifies each release with python-tuf's client
  before asking any robot anything: signatures, expiry, versions (so an
  older repository is refused), and each image's length and SHA-256. Only
  the verified copy is sent. Robots do not run a TUF client yet: they check
  the operator's token, and on the S3 MCUboot's signature.
- **Each robot keeps its own router.** The server opens one session per
  robot, so the robots' topics stay as they are (`/update/*`, `/base/state`).
  The server's own router is where the operator's confirmer listens.
- **One update protocol for both kinds of robot.** The Updater
  (`apps/common/updater.hpp`) serves `/update/begin`, `/update/chunk` and
  `/update/status`, with the same broker gate and read-back hash on both:
  - **The S3 rover's own firmware takes the update.** base_controller
    builds with `CONFIG_AIROXR_BASE_UPDATES` under MCUboot (swap-using-move,
    Ed25519). A new image confirms itself only after a self-test: the router
    is reached, every device is ready, the node is announced, and the control
    loop is running. Otherwise it restarts unconfirmed and MCUboot puts the
    old image back. Its update work runs below Core's tasks, and one priority
    above zenoh-pico's busy-polling serial read.
  - **The Linux rover has an update agent** (`apps/update_agent`), which
    plays the bootloader. It keeps A/B slots, writes the inactive one, reads
    it back and hashes it, and gives the new image a test start: the image
    must confirm itself within 30 s (base_controller's same self-test creates
    the file named by `AIROXR_UPDATE_CONFIRM`). Otherwise the agent stops it
    and starts the old one. A test interrupted by the agent itself stopping
    is reverted at its next start. The boot state is replaced atomically.
- **A rollout is staged, and halts at the first failure.** Stages run in
  order, the canary first. For each robot the server:
  1. reads its version (no answer: halt);
  2. asks for approval (none: halt);
  3. installs;
  4. waits for the new version to come back confirmed (rolled back, or not
     back in time: halt);
  5. soaks it, 20 s by default. Health means: `/base/state` keeps coming
     with its devices ready, no new `health/*` event, and the update node
     still reports the version confirmed.

  A halt starts no later robot or stage. Robots already updated keep the new
  version: the server never downgrades on its own.
- **The fleet action log is a hash chain of JSON lines.** It records each
  verified or refused release, approval asked and answered, install,
  outcome, soak, stage and halt. `airoxr-fleet log verify` reports the first
  broken line. Like a robot's log, it shows tampering but cannot prevent a
  whole rewrite.
- **The emulated S3 is power-cycled at each restart.** Espressif's QEMU
  does not boot a changed flash layout after a reset inside one process
  (decision 7). The checks' power supply (`airoxr_s3_rover_board`) starts a
  fresh QEMU on the same flash file each time the board says it is
  restarting. A serial router per boot links its UART to the robot's own
  router, which stays up.
- **Swarm task allocation is left for later.** It is not needed for the
  check, and it does not belong with updates.

## Consequences

Results are recorded in PROGRESS.md and the CI runs for each milestone.

- `tests/integration/agent_update.sh` (Linux rover alone), 5 of 5:
  - 1.0.0 installed and running;
  - an install without a token refused (needs-token);
  - 2.0.0 confirmed and active;
  - 3.0.0 (self-test fails) reverted;
  - an interrupted test reverted at the next start.
- `tests/integration/s3_rover_update.sh` (S3 rover alone):
  - the factory image runs;
  - needs-token;
  - 2.0.0 test-booted and confirmed;
  - 3.0.0 reverted by MCUboot;
  - 2.0.0 still drives.
- `tests/integration/fleet_rollout.sh` (the phase check), 7 checks:
  - 2.0.0 rolled out to both, and both drive;
  - 3.0.0 halted at the canary, with the S3 never asked;
  - 4.0.0 halted at the S3, which MCUboot reverted, while the canary keeps
    4.0.0;
  - refusals: a tampered image, an expired timestamp, unknown keys;
  - no approval: nothing installed, and both robots refuse unsigned
    installs;
  - the fleet log verifies, and one changed byte is caught.
- `fleet/tests` (fake robots on an in-memory bus): stage order and the halt
  rules, approval and the confirmer's policy, forged tokens, unreachable
  robots, release refusals including rollback, the log chain, and
  fleet.toml.

Not covered yet:

- a real robot, the update agent in the Edge image and on the Pi, and the
  server as a packaged service;
- robots verifying TUF metadata themselves;
- delegated TUF roles and threshold signing;
- a hardware watchdog to revert an image that hangs before its self-test;
- rollouts in parallel within a stage, and swarm task allocation.

This is a simulation: it makes no safety or certification claim.
