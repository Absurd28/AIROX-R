# 1. Build a framework on reused kernels, not a new kernel

- Status: accepted
- Date: 2026-12-06

## Context

AIROX-R has to run on microcontrollers (ESP32), single-board robot computers,
servers, flight computers and drone companion computers. The slow, expensive
parts of an operating system (schedulers, memory protection, drivers, network
stacks, certification evidence) already exist under permissive licences in
Zephyr, Linux with PREEMPT_RT, RTEMS and NuttX. A new kernel would take years
before it ran a robot and would bring no users until it had drivers and trust.
See [design.md](../design.md), sections 3.1 and 7.

## Decision

AIROX-R is a C++ framework (Core) plus distributions. Each variant is Core on
a reused kernel through a thin platform abstraction layer (PAL):

| Variant | Kernel |
| --- | --- |
| Nano | Zephyr |
| Edge | Linux with PREEMPT_RT (Debian, Ubuntu or Yocto) |
| Server | Linux |
| Space | F Prime on Zephyr or Linux, or cFS on RTEMS |
| Air | Linux companion computer beside PX4 or ArduPilot |

We do not fork or modify these kernels, and we do not write drivers.

## Consequences

- Work goes into what is missing: the bus, the permission broker, the action
  log, grounding for the assistant, fault handling and fleet operations.
- Core must compile without exceptions, RTTI or a heap after start-up, so the
  same code fits Nano. The host build enforces this with the same flags.
- If a kernel of our own ever makes sense, it would be a small seL4-based
  system for a later Safe variant, built on seL4 rather than replacing it.
