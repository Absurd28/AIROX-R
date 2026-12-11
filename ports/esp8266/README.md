# AIROX-R Nano Lite

**A tiny "OS" that turns an ESP8266 into a 24/7 web server, on your home network
and on the public internet, without opening a port on your router.**

An ESP8266 has an 80 MHz (here 160 MHz) CPU, about 80 KB of RAM and 4 MB of
flash. AIROX-R Nano Lite runs a website from that flash, keeps itself healthy,
and reaches the internet through one outgoing, authenticated connection to a
free Cloudflare Worker.

```
visitor --HTTPS--> Cloudflare Worker + Durable Object  (relay, keeps a last-good copy)
                          ^  one outgoing WebSocket over TLS, opened by the board,
                          |  authenticated with the board's ECDSA P-256 key
                   ESP8266 at home  (serves every page from its own flash)
                          |
                   your LAN: http://<name>.local
```

## Features

- **Website from flash:** gzip, strong ETags with 304, HEAD, a real 404 page,
  safe paths only (`[A-Za-z0-9._/-]`, no `..`, no hidden files).
- **Public over HTTPS with no router changes:** the board dials out to a
  Cloudflare Worker; your home IP stays private.
- **No shared secrets:** the board makes its own ECDSA P-256 key; the relay
  only knows the public half. Each connection signs a fresh 32-byte challenge,
  so a recorded login cannot be replayed.
- **TLS checked properly:** the board verifies Cloudflare's certificate against
  Mozilla's root list (148 roots on its file system) with an NTP-set clock.
- **Stays up when the board doesn't:** the relay keeps the last good copy of
  each page and serves it, marked `x-served-by: cloudflare-cache`, while the
  board is offline. The page says so to the visitor.
- **Heals itself:** Wi-Fi and relay reconnect with backoff (1 s to 60 s);
  hardware and software watchdogs; restart if memory fragments for 60 s;
  crash and restart counters that survive resets.
- **Easy setup:** a Wi-Fi setup access point with a captive portal; you type
  your Wi-Fi password on your phone, never in code.
- **A serial shell** for status, task stats, logs and settings.
- **Over-the-air updates on your LAN,** only when you set an OTA password.
- **Live stats** on the page itself (`/api/status`: uptime, requests, free
  memory; never the IP or Wi-Fi details).
- **Fair use built in:** the relay allows 60 requests a minute per visitor,
  queues at most 8, and answers everyone within 10 s.
- **On the AIROX-R bus (bus build):** a ROS 2-compatible node, `nano_lite`,
  with `/diagnostics` and an LED that needs a signed arming token. See
  [The bus build](#the-bus-build).

## What "OS" means here

It is a service layer, not a new kernel: the base is Espressif's Arduino ESP8266
core 3.1.2 (the Wi-Fi driver is Espressif's closed SDK). On top of it:

| Service | What it does |
| --- | --- |
| Scheduler | Cooperative tasks with periods and a 50 ms budget; overruns are logged; `ps` shows runs, longest run and overruns. |
| Log | RAM ring of recent lines, also on serial. Boot, crash and planned-restart counters in RTC memory. |
| Config store | CRC-checked record in the EEPROM sector, kept across firmware and site reflashes. |
| Health | Watchdogs on; restarts if the largest free heap block stays under 4 KB for 60 s; heartbeat LED. |
| Network | Station mode with backoff reconnect; setup access point with captive portal; mDNS `<name>.local`. |
| Web server | Port 80 on the LAN; the same files serve the relay. |
| Device key | ECDSA P-256 key made on the board from the hardware RNG; signs relay challenges. |
| Relay client | WebSocket (RFC 6455) over BearSSL TLS; binary request/response protocol. |
| OTA | ArduinoOTA on the LAN, password-protected, off without a password. |
| Shell | `help status ps log config host relay key sign setup drop reboot` |

## Repository layout

```
ports/esp8266/
  lib/        portable C++17, no Arduino: paths, MIME, ETags, WebSocket framing,
              relay protocol, scheduler, health policy (host-tested)
  firmware/   the Arduino sketch: the OS services
  site/       the website: index.html, style.css, 404.html, favicon.svg
  relay/      Cloudflare Worker + Durable Object, unit and end-to-end tests
  scripts/    setup, build, flash, LAN/public checks, soak, drop test
  tests/      host tests for lib/, relay test vectors shared by C++ and JS
  zenoh_port/ zenoh-pico platform for the ESP8266 (bus build only)
```

## Step-by-step guide

### 1. What you need

- An ESP8266 board with 4 MB flash (NodeMCU, Wemos D1 mini and similar) and a
  USB cable.
- A Linux machine or WSL2 for building (Debian 13 was used), with `python3`,
  `curl`, `cmake`, `ninja` and `ca-certificates`.
- Python with `esptool` and `pyserial` for flashing and the shell
  (`pip install esptool pyserial`).
- For the public site: Node.js 20+ and a free Cloudflare account.

### 2. Install the toolchain (once)

```bash
ports/esp8266/scripts/setup-toolchain.sh
```

This puts arduino-cli 1.6.0 and the ESP8266 core 3.1.2 in
`~/.cache/airoxr-esp8266/arduino`. Nothing is installed system-wide.

### 3. Build

```bash
ports/esp8266/scripts/host-test.sh   # optional: unit tests for lib/
ports/esp8266/scripts/build.sh
```

You get `~/.cache/airoxr-esp8266/out/airoxr_web.bin` (firmware) and `fs.bin`
(the site, gzipped, plus the root certificates). To change the website, edit
the files in `site/` and build again.

### 4. Flash

Plug the board in and find its serial port (`COM5` on Windows, `/dev/ttyUSB0`
on Linux), then:

```bash
python3 ports/esp8266/scripts/flash.py COM5 airoxr_web.bin fs.bin
```

Before the first flash, back up what is on the board:
`python3 -m esptool --port COM5 read-flash 0 0x400000 backup.bin`.

### 5. Connect it to your Wi-Fi

1. Open a serial terminal at 115200 baud (for example
   `python3 -m serial.tools.miniterm COM5 115200`) and reset the board.
2. It prints a line like
   `setup: no Wi-Fi saved. Join Wi-Fi "AIROX-R-setup-XXXX" with password ...`.
   The password is random and new on every boot. While the board is in setup
   mode it repeats the network name and password every 30 s, and typing
   `setup` shows them again.
3. On your phone, join that network. The setup page opens (or go to
   `http://192.168.4.1/`). If your phone joined this board's setup network
   before, tell it to **forget** that network first: the password is new each
   time, and a phone that retries the old one keeps getting disconnected.
4. Enter your Wi-Fi name and password, and optionally an OTA password
   (8+ characters). Tap **Save and restart**.

To get back to the setup page later, hold the **FLASH** button for 3 seconds,
or type `setup` in the shell.

### 6. Check it on your network

Open `http://aryan-portfolio.local` (or the IP printed on serial). The name is
set with the shell command `host <name>`. To run the full LAN check:

```bash
python3 ports/esp8266/scripts/check_site.py http://<board-ip>
```

### 7. Put it on the internet (Cloudflare relay)

```bash
cd ports/esp8266/relay
npm install
npm test                 # unit tests
npm run e2e              # end-to-end against a local wrangler dev + fake board
npx wrangler login --scopes account:read user:read workers:write workers_scripts:write workers_tail:read
```

The narrow `--scopes` list gives Wrangler only what the relay needs (6
permissions instead of the default 31).

1. Get the board's public key: type `key` in the shell (the first time, the
   board generates it). Copy the `04...` hex (130 characters).
2. Put it in `relay/wrangler.toml` as `DEVICE_PUBKEY = "04..."`. It is public,
   not a secret. Change `name` if you want a different address.
3. Deploy: `npx wrangler deploy`. Note the URL, e.g.
   `https://aryan-portfolio.<you>.workers.dev`.
4. Point the board at it, in the shell:
   `relay wss://aryan-portfolio.<you>.workers.dev/_device`
5. Within about 15 s the log shows `relay: connected to ...`. Check it:

```bash
python3 ports/esp8266/scripts/check_public.py https://aryan-portfolio.<you>.workers.dev
```

### 8. Everyday use

| Shell command | What it does |
| --- | --- |
| `status` | Health, memory, Wi-Fi, relay state and counters (JSON). |
| `ps` | Scheduler tasks: runs, longest run in µs, overruns. |
| `log` | The last 24 log lines. |
| `config` | Current settings (never shows secrets). |
| `host <name>` | Set the `.local` name (restart to apply). |
| `relay <wss-url>` / `relay off` | Set or turn off the public relay. |
| `key` | Show the board's public key. |
| `setup` | Start the Wi-Fi setup access point, or show its name and password again. |
| `drop` | Cut Wi-Fi for 5 s to test recovery. |
| `reboot` | Restart the board. |

**Update over the air (LAN):** with an OTA password set, and from a computer
on the same network, upload with the core's `espota.py`:
`python3 ~/.cache/airoxr-esp8266/arduino/data/packages/esp8266/hardware/esp8266/3.1.2/tools/espota.py -i <board-ip> -a <ota-password> -r -f airoxr_web.bin`
(add `-s` for `fs.bin`; that variant is not tested yet). The board connects
back to your computer to fetch the file, so allow Python through the firewall
on private networks. The board restarts on the new firmware by itself; check
`version` in `/api/status`.

### 9. Troubleshooting

- **Your phone keeps dropping off the setup network, and the setup page never
  opens:** the phone is retrying an old password. Forget the
  `AIROX-R-setup-...` network on the phone, type `setup` in the shell to see
  the current password, and join again.
- **`relay: TLS connect ... failed`:** check the clock line (`relay: clock set
  by NTP`) and that `fs.bin` was flashed (it holds the root certificates).
- **`upgrade refused: HTTP/1.1 4xx`:** the URL path must end in `/_device`.
- **Relay closes with code 4001:** the key in `wrangler.toml` doesn't match
  the board's `key` output; redeploy with the right one.
- **The public site says the board is offline:** the board is off or
  reconnecting; the relay serves the last good copy meanwhile.
- **`sched: task ... ran N ms` lines:** a task ran over its 50 ms budget. A
  full TLS handshake takes about 6 s and shows up here; it is expected.

### 10. Restore the previous firmware

Write the backup you made in step 4 back:
`python3 -m esptool --port COM5 write-flash 0 backup.bin`.

## The bus build

The **bus build** puts the board on the AIROX-R bus as the node
`nano_lite`. It runs AIROX-R Core and zenoh-pico in the same cooperative
loop as the website. An ESP8266 cannot hold the public relay and the bus at
once, so this is a separate firmware:

| | Web build (default) | Bus build |
| --- | --- | --- |
| LAN website | yes | yes |
| Public site through the relay | yes | no (the relay serves its saved copy) |
| AIROX-R bus | no | yes |
| GPIO2 (blue LED) | heartbeat blink | `/nano/led` |

On the bus:

- **`/diagnostics`** (`diagnostic_msgs/DiagnosticArray`), every second:
  uptime, free heap, largest free block, boots, requests, bus reconnects,
  armed, LED.
- **`/nano/arm`** (`airoxr_msgs/ArmRequest`): arms the node with a token
  signed by the operator's key (`scripts/airoxr-token.py`). It disarms
  without one.
- **`/nano/led`** (`std_msgs/Bool`): goes through the permission broker. It
  is refused unless armed, and the result is read back from the pin.

Build, flash and configure:

```bash
ports/esp8266/scripts/build.sh --bus    # out-bus/airoxr_web_bus.bin
python3 ports/esp8266/scripts/flash.py COM5 airoxr_web_bus.bin
```

Then, on the serial shell:

```text
bus tcp/<router-ip>:7447   # the Zenoh router (zenohd): an IPv4 address and port
bus key <64 hex digits>    # the operator's public key, from airoxr-token.py keygen
reboot
bus                        # state, memory, and the node's counters
```

The board needs a Zenoh router on your LAN (`scripts/get-zenohd.sh` fetches
one for Linux). To go back to the public site, flash the web build
(`airoxr_web.bin`). Settings in the second record are kept, and the web build
ignores them.

Results on the real board (11 December 2026, zenohd in WSL):

| Check | Result |
| --- | --- |
| `/diagnostics` | decoded in WSL with `tests/integration/nano_diag.py`, 1 Hz |
| LED | refused when disarmed (logged `deny nano/led-on led not-armed`); on when armed, read back from the pin and seen lit |
| Router stopped for 60 s, then restarted | LAN site 44 of 44 answered while it was down (slowest 2.2 s); rejoined 8 s after the restart; subscriptions worked again |
| 30-minute soak, 1 request/s | 1,782 requests, **0 errors, 0 restarts**; `/diagnostics` gaps 0.87–1.10 s; free heap 6.5–9.1 KB; largest free block 4.4 KB throughout |
| 30-minute soak (`d3572c5`), 1 request/s | 1,776 requests, **0 errors, 0 restarts**; `/diagnostics` gaps 0.15–1.85 s; free heap 6.2 KB and up; largest free block 5.0 KB and up. The boot before it restarted itself: its largest block came up at 4,000 B. |
| Six boots, after the memory fixes (512-byte batches, 4-record action log) | free heap 11,408 B on every boot; largest free block 6.0–9.5 KB; no restarts |
| Two 30-minute soaks, after the memory fixes | 1,715 and 1,721 requests, **1 error each, 0 restarts**; each had one `/diagnostics` gap of about 5.7 s, from slow LAN requests (see Known issues); largest free block 4.1 KB and up |

Memory, measured on the board:

| | Bytes |
| --- | --- |
| Static RAM, web / bus build | 40,388 / 48,100 (with the bus build's own 6 KB loop stack) |
| Bus objects (8-record action log) | 6,800 |
| Opening the Zenoh session (1 KB batches) | about 8,200 |
| Starting the node (declarations, liveliness tokens) | about 9,600 |
| Free heap once connected | 11,408 with 512-byte batches and a 4-record log (about 9,000 before) |
| Largest free block once connected | 6.0–9.5 KB over six boots (4.0–5.7 KB before) |
| Loop stack peak | 5,344 of 6,144 (checking a token's signature) |

## Test results

All numbers are from the real board (ESP8266EX, 4 MB, NodeMCU-style, CH340)
and the deployed relay, on 6 December 2026 (the OTA row on 10 December).
Nothing below was simulated unless it says so.

| Test | How | Result |
| --- | --- | --- |
| Host unit tests (`lib/`) | `scripts/host-test.sh`, C++17, ASan + UBSan, warnings as errors | 105 checks, all pass |
| Relay unit tests | `npm test` (vitest): protocol bytes match the C++ side, ECDSA verify, path rules | 35 / 35 pass |
| Relay end-to-end | `npm run e2e`: real Worker in `wrangler dev` + a fake board | 40 / 40 pass: bad signature and replayed login refused, site served, 304, 404, HEAD, 405, board replaced, saved copies while offline, 10 s answer limit, queue of 8, unresponsive board dropped, rate limit |
| Board signature vs relay verifier | board `sign <random nonce>`, checked with the relay's `verifyAuth` | verifies; a one-bit change is refused |
| LAN site | `scripts/check_site.py`, by IP and by `.local` name | 73 / 73 pass: every page byte for byte (gzip and plain), ETag/304, 404 page, path tricks refused, HEAD, 405, no header leaks between requests, status hides IP and Wi-Fi |
| LAN soak | `scripts/soak.py`, 30 min at 2 requests/s | 3,601 requests, **0 errors, 0 restarts**; median 63 ms, p95 110 ms, max 297 ms; free heap 40.4–41.9 KB |
| Public site | `scripts/check_public.py` through Cloudflare | all pass; every page `x-served-by: esp8266` and byte for byte; HTML gets no ETag from Cloudflare (noted) |
| Phone | the site opened on a phone over mobile data | pass |
| Wi-Fi drop | `scripts/drop_test.py`: Wi-Fi cut for 5 s | LAN back after 18.3 s, public back after 19.5 s (limit 60 s); saved copy served while down |
| Public soak | `scripts/soak.py`, 2 hours at 0.9 requests/s through Cloudflare | 6,481 requests, **0 errors, 0 restarts, 0 unplanned reconnects**; median 563 ms, p95 954 ms, max 3.0 s; free heap 9.1–9.5 KB |
| OTA update (10 Dec) | `espota.py` from a laptop on the LAN, 0.1.0 to 0.1.1, password-protected | pass: board restarted on 0.1.1 by itself, 0 crashes; LAN back at 11 s, relay reconnected at 94 s (75 s of that waiting for NTP); public site `x-served-by: esp8266` again, saved copy served in between |

Board counters after the 2-hour public soak: 6,631 relay requests
(1,088 answered 304, 1,081 were 404s from the test), 0 crashes since this
firmware was flashed, relay task over budget on most requests (each relay
request takes about 150 ms of TLS work), largest free heap block down from
8.1 KB to 5.7 KB (see Known issues).

Bugs the tests found and that are fixed: header values leaking between LAN
requests (a core `String::clear()` quirk), the setup password cut in the log,
a relay queue that made later visitors wait 90 s, `br_ec_keygen` crashing on
flash-resident tables, Cloudflare's long upgrade headers, a timer wrap that
dropped every connection, `WiFi.disconnect()` erasing the credentials, and a
dead board connection making every visitor wait 10 s.

## Known issues

- **A slow LAN request delays the bus.** The web server and the bus share
  one loop. In two 30-minute soaks, LAN requests sometimes took 0.3–2 s for
  about 30 s at a time, and `/diagnostics` then paused for up to 5.7 s
  (one failed request per soak, no restarts). The heap was healthy at
  those moments, so the cause looks like Wi-Fi TCP; it was not seen in
  earlier soaks the same day.
- **Memory is tight.** The bus build's largest free block settles at
  6.0–9.5 KB after connecting (the restart limit is 4 KB), and dipped to
  4.1 KB once during a soak. Its loop stack peaks at 5.3 KB of 6 KB. More
  topics or features would cut into both.
- **The bus build is not on the public board.** The board runs the web
  build, 0.1.1. The 0.2.0 web build adds the `build` and `bus` fields to
  `/api/status`, but has not been installed yet.

- **Heap fragmentation while the relay is connected.** Over 2 hours the
  largest free block fell from 8.1 KB to 5.7 KB. If it stays under 4 KB for
  60 s, the health policy restarts the board (about 20 s, during which the
  relay serves the saved copy). Likely cause: file and TLS buffers allocated
  and freed in between. Not yet investigated further.
- **Most results above were measured on 0.1.0.** 0.1.1 only adds the
  setup-password reprint; it was installed over the air and checked as shown
  in the OTA row.
- **The NTP clock can be slow after a restart.** After the OTA restart the
  board waited 75 s for NTP before it could open the relay; the saved copy
  covered visitors meanwhile. Seen once; not yet investigated.
- **The relay task runs over its 50 ms budget** on most relay requests and
  for about 6 s on a full TLS handshake; the LAN site waits meanwhile.
- **The keep-alive round trip grows slowly** while the relay stays connected
  (from about 116 ms to 165 ms over the 2-hour soak). Not yet investigated;
  it may be the same fragmentation as above.

## Versions

| Version | Changes |
| --- | --- |
| 0.2.0 | The bus build (see [The bus build](#the-bus-build)). The web build adds `build`, `bus` and `bus_published` to `/api/status` and a second settings record. Not yet installed on the public board. |
| 0.1.1 | In setup mode, the setup network's name and password are repeated on serial every 30 s, and `setup` shows them again; the password no longer goes into the log buffer. |
| 0.1.0 | First release: everything under Features, tested as shown under Test results. |

## Milestones

| Milestone | What was built | Check |
| --- | --- | --- |
| M1. OS core and LAN website | Scheduler, log, config, health, shell, LittleFS site, LAN server, mDNS, setup portal | LAN checks, 30-minute soak at 2 requests/s |
| M2. Public relay | Device key, WebSocket/TLS client, relay protocol; Cloudflare Worker + Durable Object with saved copies, queue, rate limit | Unit + end-to-end tests; board signature verified by the relay code; public checks; phone over mobile data |
| M3. 24/7 hardening | OTA, low-memory restart policy, crash counters, backoff, Wi-Fi drop recovery | Drop test under 60 s; 2-hour public soak; OTA update 0.1.0 to 0.1.1 |
| M4. On the AIROX-R bus (AIROX-R Phase 2b) | Cooperative Core, zenoh-pico platform, `nano_lite` node, bus build | `/diagnostics` decoded; LED refused disarmed and on armed; router restart; 30-minute soak |

## Design decisions

- **Service layer on the Arduino core, not a new kernel.** The Wi-Fi driver is
  Espressif's closed SDK, and writing kernels or drivers is out of scope.
- **Outgoing relay instead of port forwarding.** Works behind carrier-grade
  NAT, keeps the home IP private, and gives visitors HTTPS without the ESP8266
  serving public TLS itself.
- **ECDSA P-256 challenge/response.** No shared secret exists anywhere, so
  there is nothing to leak from the Worker or the repo.
- **Own WebSocket client (~400 lines).** The common library is LGPL; framing
  and parsing live in `lib/` and are tested on the host.
- **Saved copies in Durable Object SQLite, not the Cache API.** The Cache API
  does nothing on `workers.dev` addresses. Pages are written only when they
  change.
- **Root certificates from Debian's `ca-certificates`** (Mozilla's list), so
  the build needs no download from the CA database.

## Limits and honest caveats

- **One request at a time** on the relay path; the relay queues up to 8 and
  answers within 10 s, from the saved copy if needed.
- **The first visitor after a silent outage** (e.g. Wi-Fi gone without a
  goodbye) waits up to 10 s; after that the relay knows and answers at once.
- **A full TLS handshake takes about 6 s** at 160 MHz, during which the LAN
  site does not answer. A resumed session takes about 0.5 s.
- **Free memory is tight while the relay is connected** (about 9–10 KB).
- **Cloudflare drops the ETag on HTML** at `workers.dev`, so HTML is re-sent
  instead of answered with 304 (CSS and SVG still revalidate).
- **No flash encryption on the ESP8266:** the Wi-Fi password and the device
  private key are stored readable on the board. Anyone holding the board can
  read them.
- **Free Cloudflare plan:** 100,000 requests a day.
- This is a hobby web server, not a safety or security product.

## Licence

Apache-2.0. The Arduino ESP8266 core and BearSSL are under their own licences
(LGPL-2.1 and MIT); they are used as libraries, not copied here.
