# 6. Nano Lite on the bus: a cooperative Core, zenoh-pico on the ESP8266, and a separate bus build

- Status: accepted
- Date: 2026-12-11

## Context

Nano Lite (`ports/esp8266`) is the smallest member of the family. It is an
ESP8266 that serves a website on the LAN and, through an outgoing relay, on
the public internet. Until now it shared nothing with Core. The roadmap's
next step was for it to join the family: the same Node API, the same message
format, and the same bus.

The ESP8266 makes that hard:

- **No threads.** The Arduino core runs one loop. Core's platform layer
  (periodic tasks, mutexes, the watchdog's monitor) and zenoh-pico's read
  and lease tasks all assumed threads.
- **No zenoh-pico platform.** zenoh-pico 1.10.2 supports the ESP32 but not
  the ESP8266. It does have a hook, `ZP_SYSTEM_PLATFORM_HEADER`, for supplying
  one without patching it.
- **About 80 KB of RAM in all.** With the public relay connected, the
  board had about 9 KB of free heap. Its health policy restarts it if the
  largest free block stays under 4 KB for 60 s.

## Decision

- **A third platform layer, cooperative** (`AIROXR_PAL_COOPERATIVE`).
  - Periodic tasks register in a table, and `pal::run_due()` runs the ones
    that are due. Nano Lite's scheduler calls it.
  - Mutexes do nothing.
  - The watchdog's monitor is one more cooperative task.
- **zenoh-pico in single-threaded mode**, with our own ESP8266 platform
  (`ports/esp8266/zenoh_port`).
  - TCP client only, over the Arduino core's `WiFiClient`.
  - Reads never block.
  - Interest and matching are off. Core uses neither, and with interest on,
    the board kept copies of remote declarations.
  - 512-byte batches. A handshake gives up after 3 s, not 10.
  - zenoh-pico's own reconnect task retries every second, and each try
    blocks the single loop. So the TCP layer backs off by itself: 1 s,
    doubling up to 30 s, until the router sends a byte. A connection the
    router closes fails at once.
- **The host preset `nano-coop-host` is the board's configuration on Linux.**
  CI tests the board's code path, including against stock ROS 2 tools.
- **`apps/nano_node` is one portable module**, used by a host app and by the
  firmware.
  - It publishes `diagnostic_msgs/DiagnosticArray` on `/diagnostics` at
    1 Hz: uptime, free heap, largest block, boots, requests, bus reconnects,
    armed, LED.
  - `/nano/arm` takes a signed token. The arming code is shared with the
    base controller (`apps/common/arming`).
  - `/nano/led` (`std_msgs/Bool`) is an actuation through the broker. It is
    refused unless armed, and the result is read back from the pin.
- **Two builds of one firmware source.**
  - The **web build** keeps the public relay and has no bus.
  - The **bus build** has the LAN site and the bus, but no relay.
  - Both together do not fit. Core and zenoh-pico add about 5 KB of static
    data, and the bus needs about 25 KB of heap. With the relay connected,
    the board had about 9 KB.
  - The public board runs the web build. The bus build is flashed for bus
    work.
- **The bus build has its own 6 KB loop stack.**
  - By default the loop's 4 KB stack shares the system stack area.
    zenoh-pico's declare path overflowed it and corrupted the SDK's frames
    (Exception 2, a crash loop).
  - The bus build opts out of "extra 4k" and sets `CONT_STACKSIZE`, with its
    own arduino-cli core cache per stack size. arduino-cli's cache key
    ignores extra flags.
- **The bus build's LED is GPIO2,** the ESP-12 module's blue LED, which is
  the one LED every NodeMCU-style board has. The board here has no LED on
  GPIO16. The bus build has no heartbeat blink.

## Consequences

- **The real board passed its checks**, against zenohd in WSL:
  - Its `/diagnostics` decode in WSL.
  - The LED was refused when disarmed. It was on when armed, by read-back,
    and Aryan saw it lit.
  - With the router stopped for 60 s, the LAN site answered every request
    (44 of 44, the slowest 2.2 s). The board rejoined 8 s after the router
    came back, and its subscriptions worked again.
  - Two 30-minute soaks at 1 request a second had 0 site errors, 0
    restarts and no `/diagnostics` gap over 1.9 s. Free heap stayed at or
    above 6.2 KB. The second soak ran on the final build.
- **Memory, and the action log's floor.**
  - With 1 KB batches and an 8-record action log, the largest free block
    after connecting was 4.0–5.7 KB, depending on the boot. On one boot in
    four the board came up at 4,000 B, under the health policy's 4,096 B,
    and restarted itself after 80 s.
  - Two changes fixed that: 512-byte batches, and an action log of 4
    records on the ESP8266. Core's floor for the log came down from 8 to 4
    for this (Aryan's decision). The log stays hash-chained, and the board
    also prints every decision to its serial log. Six boots then settled at
    6.0–9.5 KB, with 11.4 KB free on each.
  - The loop stack's peak is 5.3 KB of 6 KB, when checking a token's
    signature. An overflow crashes the board, and it restarts disarmed.
- **A slow LAN request delays the bus.** The web server and the bus share
  one loop. Two 30-minute soaks of the final build each had one stall of
  about 5.7 s in `/diagnostics` and one failed request, with no restarts.
  The board's log showed the web task taking 0.3–2 s per request for about
  30 s around each stall, while the heap was healthy: slow Wi-Fi TCP, not
  memory. Earlier soaks the same day had none. A board with tasks (the
  ESP32-S3 Nano) can keep the bus apart from the web server.
- **The public site and the bus cannot run at once on an ESP8266.** A board
  with more RAM (the ESP32-S3 Nano) is where both fit.
- **A cooperative watchdog cannot catch a task that hangs**, because a hang
  stops every task. The ESP8266's hardware and software watchdogs are the
  backstop.
- **Time is SNTP, unauthenticated,** as in
  [decision 5](0005-device-layer-and-mujoco.md).
- **On the Windows test machine,** Smart App Control blocked the zenohd
  Windows build, and Docker Desktop would not start. For the checks, zenohd
  ran in WSL behind a temporary port forward. That is test setup, not part
  of AIROX-R.
