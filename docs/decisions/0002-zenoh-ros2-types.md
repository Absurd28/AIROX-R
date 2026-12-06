# 2. Zenoh transport with ROS 2 message types

- Status: accepted, to be proven in Phase 1
- Date: 2026-12-06

## Context

One message bus has to span microcontrollers, robot computers and servers,
and robots built on AIROX-R must work with ROS 2. DDS works poorly across
networks and is heavy on microcontrollers. micro-ROS needs an agent process
per microcontroller link and describes itself as not yet production-ready.
Zenoh has a full implementation for Linux and zenoh-pico for
microcontrollers, and rmw_zenoh is a Tier 1 ROS 2 middleware.
See [design.md](../design.md), section 3.3.

## Decision

- Transport: Zenoh (zenoh-pico on Nano).
- Data model: ROS 2 `.msg`, `.srv` and `.action` definitions.
- Wire encoding: CDR, following rmw_zenoh's key expressions and liveliness
  conventions.
- micro-ROS (XRCE-DDS) stays available as a second transport behind Core's
  bus interface.

## Consequences

- If the conventions match, ROS 2 nodes on rmw_zenoh see Core topics as
  ordinary ROS 2 topics with no bridge. This is the design's largest
  assumption. Phase 1's check requires a stock ROS 2 node on rmw_zenoh to
  receive a topic published from an ESP32.
- If it fails, we fall back to `zenoh-bridge-ros2dds` or micro-ROS without
  changing application code, because apps only see Core's API.
- Message types are generated in two forms: standard containers on Linux,
  fixed-capacity containers on Nano and Space.
