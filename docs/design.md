# A robotics OS family should be one framework on reused kernels, not a new kernel

*AIROX-R research and design study, 6 December 2026. Written before any code existed. Facts were checked against current documentation this week; references in square brackets point to the Sources section.*

## 1. Executive summary

**The question.** Should we build a new open-source OS family for robots, inspired by AIRUX and written in C++, with variants from an ESP32 up to servers and satellites? And if so, how?

**What the survey found.** Robotics already runs on a small set of mature systems. Microcontrollers use FreeRTOS, Zephyr, NuttX or ChibiOS. Robot computers use Linux, now with real-time preemption in the mainline kernel since 6.12, with ROS 2 as the middleware. Certified products use QNX, VxWorks or SAFERTOS. Spacecraft use NASA's cFS or JPL's F´ on RTEMS, VxWorks or Linux. Drones use PX4 on NuttX or ArduPilot on ChibiOS. seL4 is the only kernel with full formal proofs. Each layer is good at its job. **What none of them provides is a standard way to make a robot's actions safe to delegate**: a permission check enforced in code on every action, a tamper-evident log, verification that targets exist and that actions took effect, and a local assistant that can propose but never control. That is exactly what AIRUX built for a desktop.

**The recommendation.** The project is named **AIROX-R**.

1. **Do not write a kernel or drivers.** A production kernel and its ecosystem take 3–10 years and tens of person-years even with company backing (seL4: about 25 person-years; Zephyr: about three years and 500 contributors to its first LTS).
2. **Build a C++ framework, "Core"**, that runs unchanged on reused kernels: a typed message bus, a permission broker, an action log, health and fault handling, parameters and an update agent. Use **Zenoh** as the transport and **ROS 2 message types** as the data model, so ROS 2 nodes running `rmw_zenoh` (Tier 1 in ROS 2 Lyrical) can join with no bridge; that compatibility is the first thing to prove.
3. **Ship it as five variants from one source tree** (AIROX-R Nano, Edge, Server, Space and Air), selected with CMake presets and Kconfig:
   - **Nano**: Zephyr on ESP32-S3/C6 and other MCUs.
   - **Edge**: Ubuntu 26.04 or Debian 13, or a Yocto image, with PREEMPT_RT on a Raspberry Pi 5 or Jetson.
   - **Server**: Debian, for fleets and the cloud.
   - **Space**: F´ on Zephyr or Linux, or cFS on RTEMS for qualified LEON missions.
   - **Air**: a companion-computer image beside PX4 or ArduPilot.

   A certified **Safe** variant waits for a partner and a certified kernel (QNX, SAFERTOS or seL4). Medical is left out.
4. **Carry AIRUX's ideas down as far as they fit.**
   - The permission broker, action log, entity check and read-back work everywhere, down to a few kilobytes on an ESP32.
   - The LLM assistant, memory vault, multi-agent slots, worker swarm and load controller belong on Edge and Server only.
   - In space the assistant stays on the ground.
   - **The LLM is never in a control loop and never the last line of defence.**
5. **Language.**
   - C++17/20 in a MISRA C++:2023 subset (no exceptions, RTTI or heap after initialisation) on microcontrollers and in space.
   - C++20/23 on Linux.
   - C stays where the reused kernels and drivers are C.
   - Rust is recommended for the update agent and network-facing parsers.
6. **Licence:** Apache-2.0, for its patent grant and compatibility with Zephyr, NuttX, ROS 2, F´ and cFS.

**Effort.** An MVP of Nano + Edge + a lite assistant on one reference robot (ESP32-S3 motor controller, Raspberry Pi 5 brain, ROS 2 and MuJoCo simulation) is about **4–6 months** for one developer with AI help. Server, Air and a Space prototype add roughly 8–11 months after that. Certification is not a coding task: it needs money, an assessor and a partner.

**Main risks.** Scope (five variants is a company's roadmap); an LLM causing physical harm (handled by keeping it out of control loops and enforcing limits in code and hardware); Zephyr's ESP32 support lagging ESP-IDF; and maintainer time, since this starts as a one-person project.

## 2. Survey: operating systems used in robotics today

Robotics software sits in three layers, and the systems below fit into them differently:

- **Kernels and RTOSes** schedule tasks and own the hardware: FreeRTOS, Zephyr, NuttX, ChibiOS, RTEMS, VxWorks, QNX, Linux and seL4.
- **Frameworks and middleware** give robots their messages and structure: ROS 2, micro-ROS, cFS, F´, PX4 and ArduPilot.
- **Distributions and image builders** turn the first two into something installable: Ubuntu, Ubuntu Core, Yocto and Buildroot.

A new "robotics OS" competes mainly in the middle layer, which is why this study recommends reusing the bottom layer.

### 2.1 Side by side

Footprints are the smallest documented configurations, not typical robot builds. "None" under certification means no certificate was found for the open-source edition. Sources for every cell are in the sections that follow.

| System | Kind | Licence | Language | Real-time | Footprint | Hardware | Communication | Safety certification | Main domains |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| ROS 2 (Lyrical) | Middleware on a host OS | Apache-2.0 | C++20, Python | Best effort; RT with PREEMPT_RT and care | No official figure; Linux-class | Ubuntu 26.04 and Windows 11 (Tier 1); Debian 13 and Yocto (Tier 3) | DDS (Fast DDS default), Cyclone, Connext, Zenoh | None | Research, AMRs, arms, autonomy |
| micro-ROS | ROS 2 client for MCUs | Apache-2.0 | C | Inherits RTOS; no allocation after init | Tens of KB RAM | FreeRTOS, Zephyr, ESP-IDF (ESP32 to C6), Pico, Arduino | Micro XRCE-DDS over serial, UDP, BLE, 6LoWPAN; agent on host | None; "not ready for production" per README | Hobby, research, MCU nodes |
| Zenoh / zenoh-pico | Pub/sub/query protocol | EPL-2.0 or Apache-2.0 | Rust; C for pico | Not an RTOS | zenoh-pico <50 KB, ≈15 KB trimmed | Linux, Windows, Zephyr, FreeRTOS, ESP-IDF, Pico | UDP, TCP, serial; ROS 2 via rmw_zenoh (Tier 1) | None | Robots across networks, IoT |
| Apex.OS | Safety-oriented ROS 2-compatible SDK | Commercial | C++ | Deterministic, no runtime allocation | Not published | Automotive ECUs (not detailed) | Apex.Ida: shared memory, DDS, SOME/IP, CAN | ISO 26262 ASIL B (current vendor page) | Automotive, industrial |
| FreeRTOS | MCU kernel | MIT | C | Hard, preemptive; SMP since v11 | Kernel ≈4–9 KB | 40+ MCU architectures | Queues, semaphores, stream buffers; FreeRTOS-Plus-TCP; micro-ROS | None for FreeRTOS; SAFERTOS (paid): IEC 61508 SIL 3, ISO 26262 ASIL D | Hobby, IoT, industrial |
| ESP-IDF | MCU SDK on FreeRTOS | Apache-2.0 | C (C++ supported) | Hard (FreeRTOS, dual-core SMP) | Runs in 520 KB SRAM ESP32 parts | ESP32, S3, C3, C6, P4 | Wi-Fi, BLE, 802.15.4, lwIP; micro-ROS | None | Hobby, IoT, small robots |
| Zephyr | MCU RTOS | Apache-2.0 | C (C++ supported) | Hard; preemptive, cooperative, EDF, SMP | From 8 KB | ~12 architectures, 1,200+ boards | IPv4/6, BLE, CAN, MQTT, CoAP; micro-ROS; zenoh-pico | In progress: IEC 61508 SIL 3 target for a subset | Industrial, IoT, wearables, robots |
| NuttX | MCU RTOS, POSIX | Apache-2.0 | C | Hard; FIFO, RR, sporadic, priority inheritance | ≈32 KB simple, 64–100 KB rich | 15+ architectures, 300+ boards | POSIX queues, BSD sockets, uORB (in PX4); micro-ROS | None | Drones (PX4), consumer devices |
| ChibiOS | MCU RTOS + HAL | GPLv3 / Apache-2.0 by component | C | Hard; context switch ≈1.2 µs at 72 MHz | Kernel ≈1.2–5.5 KB | Mainly STM32 | Mailboxes, queues; MAVLink in ArduPilot | None | Drones (ArduPilot) |
| RTEMS | RTOS for larger CPUs | GPL-with-exception → BSD-2 (in progress) | C, Ada | Hard; SMP | Not documented | 18 architectures, ≈200 BSPs | POSIX, FreeBSD TCP/IP; cFS Software Bus | ESA pre-qualification data (ECSS) for GR712RC, GR740, GR765 | Space |
| VxWorks | Commercial RTOS | Proprietary | C, C++17, Rust | Hard | Not published | Arm, Power, x86, RISC-V; 100+ BSPs | TSN, networking; ROS 2 via Labs kit | Cert editions: DO-178C DAL A, IEC 61508 SIL 3, ISO 26262 ASIL D (vendor) | Aerospace, defence, industrial robots (KUKA) |
| QNX 8 | Commercial microkernel RTOS | Proprietary (free non-commercial) | C, C++ | Hard; microkernel isolation | Not published | Arm64, x86-64; Pi 4/5 images | POSIX message passing; ROS 2 ported | QNX OS for Safety: ISO 26262 ASIL D, IEC 61508 SIL 3, IEC 62304 Class C | Automotive, medical, robots |
| Linux + PREEMPT_RT | General-purpose kernel with RT | GPL-2.0 | C (Rust growing) | Soft/firm; worst case tens to hundreds of µs, hardware-dependent | Tens of MB and up | x86-64, ARM64, RISC-V (32-bit ARM since 7.1) | Everything: DDS, Zenoh, shared memory, CAN, EtherCAT | None (general) | ROS 2 robots, AMRs, research |
| seL4 | Verified microkernel | GPLv2 kernel, BSD user level | C | Hard with MCS (budgets and periods) | Kernel ≈9 KLOC | Arm, AArch64, RISC-V 64, x86-64 | IPC, notifications; Microkit channels | Formal proofs (not a certificate) | Defence, automotive, high assurance |
| NASA cFS | Flight software framework | Apache-2.0 | C | Inherits RTOS | Not published | Linux, RTEMS, VxWorks, QNX | Software Bus on CCSDS message IDs; CFDP | NASA Class A artefacts via test framework | Spacecraft (40+ NASA missions) |
| F Prime (F´) | Flight software framework | Apache-2.0 | C++ (C++11 rules) | Inherits RTOS; rate groups | Fits Pico-class MCUs (RP2040) | Linux, VxWorks 7, Zephyr; bare metal in progress | Typed ports; CCSDS TM/TC/AOS, SDLS, CFDP | None (mission-qualified) | CubeSats, Ingenuity, instruments |
| PX4 | Autopilot | BSD-3-Clause | C++ | Hard on NuttX | 1–2 MB flash, 256 KB RAM on older Pixhawks | Pixhawk family; Linux | uORB; MAVLink; uXRCE-DDS to ROS 2 | None | Drones, VTOL, rovers |
| ArduPilot | Autopilot | GPL-3.0 | C++ | Hard on ChibiOS | Not checked | Pixhawk, Cube, Linux boards, ESP32 | MAVLink; AP_DDS to ROS 2 (Humble) | None | Drones, planes, boats, rovers |
| Yocto Project | Image builder | Mixed open source | Python (BitBake) | As the kernel built | Set by the image recipe | Any Linux target | meta-ros for ROS 2 | None | Production embedded Linux |
| Ubuntu Core | Immutable Linux distro | Mixed open source | n/a | Optional RT kernel | Larger than a Yocto image (not measured here) | x86-64, Arm64 boards | Snaps; ROS snaps | None | Robot fleets, IoT |

### 2.2 ROS 2, micro-ROS and robot middleware

**ROS 2** is middleware, libraries and tools that run on a host OS; it is not an operating system. Its code is Apache-2.0 [M1]. The current long-term release is **Lyrical Luth** (May 2026, supported to May 2031), alongside Jazzy (to May 2029) and Humble (to May 2027); Kilted reached end of life in November 2026 [M2][M3]. Lyrical's Tier 1 platforms are Ubuntu 26.04 (amd64 and arm64) and Windows 11; **Debian 13 is Tier 3**, as is Yocto [M4]. Lyrical moves from C++17 to **C++20** [M4]. Below the client libraries sits a pluggable middleware layer (RMW). In Lyrical, Fast DDS (the default), Cyclone DDS, Connext and **rmw_zenoh** are all Tier 1; rmw_zenoh uses a router (`rmw_zenohd`) for discovery [M4][M5][M6]. ROS 2 is designed with real time in mind but guarantees nothing: the official guidance is a PREEMPT_RT kernel, locked memory and no allocation on the hot path, and `ros2_control` runs its controller manager at `SCHED_FIFO` priority 50 [M7][M8]. Security (SROS2) uses DDS-Security plugins for authentication, access control and encryption, and is off by default [M9]. No official footprint figure exists.
*Strengths:* the ecosystem (Nav2, MoveIt, ros2_control, Gazebo), permissive licence, choice of transport. *Weaknesses:* not certified; real time is best effort; DDS discovery and tuning are complex; a new LTS every two years forces migrations.

**micro-ROS** puts the ROS 2 client API (rclc) on microcontrollers over **Micro XRCE-DDS**, an implementation of the OMG DDS-XRCE standard, with an agent on a host that bridges into the DDS graph [M10][M16]. It runs on FreeRTOS and Zephyr (NuttX has dropped out of the setup tool's build matrix) and on ESP-IDF for the ESP32, S2, S3, C3 and C6 [M11][M12]. It needs "tens of kilobytes" of RAM; on an ESP32 each publisher costs about 400 bytes, each subscriber about 500 [M10][M13]. Transports are serial, UDP, 6LoWPAN, Bluetooth and custom; the agent also speaks CAN FD on Linux [M10][M14]. It is actively maintained for Humble through Lyrical, but its own README still says it is **not ready for production use** [M11].

**Zenoh and zenoh-pico.** Eclipse Zenoh is a publish/subscribe/query protocol that works across networks, not only on a LAN. **zenoh-pico**, its C implementation for small devices, is dual-licensed EPL-2.0/Apache-2.0 and runs on Zephyr, FreeRTOS, ESP-IDF, Arduino, Raspberry Pi Pico and others over UDP, TCP or serial [M18]. Its footprint is under 50 KB, about 15 KB when trimmed; a basic Pico W build is about 80 KB of flash [M19][M20].

**Other buses.** **DDS** (OMG DDS 1.4, DDS-Security 1.2) is the default ROS 2 transport [M15][M17]. **MAVLink** is the drone protocol of PX4 and ArduPilot; v2 supports message signing [M21]. **Eclipse iceoryx2** provides zero-copy shared-memory IPC (Rust core with C and C++ bindings, Apache-2.0) on Linux, QNX and others [M22]. **CSP** serves CubeSat buses (section 2.6).

**Safety-certified and vendor stacks.**

- **Apex.AI's Apex.OS** combines Apex.Grace (a ROS 2-compatible framework with no runtime allocation) and Apex.Ida (transport). The vendor's current pages say it is certified to **ISO 26262 ASIL B** as Apex.OS Cert; 2021 material claimed ASIL D [M23].
- **AUTOSAR** Classic (MCUs, hard real time) and Adaptive (POSIX, service-oriented, latest R26-11) are the automotive standards [M24][M25].
- **eSOL eMCOS POSIX** is certified to ISO 26262 ASIL D [M27].
- **NVIDIA JetPack 7** (Ubuntu 24.04 with a real-time kernel) and **Isaac ROS 5.1** target ROS 2 Lyrical on Jetson Thor and Orin [M28][M29]. The IGX Thor safety island is IEC 61508 SIL 3-capable, but "Halos for Robotics" is under assessment, not certified [M30][M31].
- **Ubuntu** now ships its real-time kernel free from 26.04 [M32]. **Autoware** (Apache-2.0) is the open self-driving stack and claims no certification [M26].
- **Space ROS** (PickNik with Open Robotics, based on Jazzy) aims at "certification-ready" space robotics and was selected for NASA's Fly Foundational Robotics mission [M33][M34].

**Safety standards and what they mean for software.** ISO 10218-1/-2 (2025) covers industrial robots and absorbs the collaborative-robot technical specification; ISO 13482 covers personal-care robots; IEC 61508 (edition 3 expected in 2027) is the generic functional-safety standard; ISO 13849-1:2023 has explicit software clauses; IEC 62304 covers medical software; DO-178C covers airborne software [M35]–[M40]. The practical consequence: **a general-purpose stack (Linux, ROS 2, an LLM agent) cannot itself carry a SIL or PL claim.** Certified robots pair the "smart" stack with a separate, certified safety channel (a safety PLC, a safety island or a certified RTOS) that can override it.

**Simulation and test tools** (used in section 6.3):

- **Gazebo Jetty** (LTS to 2031) pairs with Lyrical [M41], and **MuJoCo** 4.1.0 is Apache-2.0 [M42].
- **Isaac Sim** needs at least an RTX 4080 with 16 GB VRAM, so a 6 GB laptop GPU such as an RTX 4050 is below its minimum [M43].
- **Renode** added ESP32 and ESP32-S3 in November 2026, booting Zephyr but without Wi-Fi or Bluetooth models [M44].
- **Espressif's QEMU fork** emulates the ESP32, S3 and C3, also without Wi-Fi [M45]. **Wokwi** simulates ESP32, STM32 and RP2040/RP2350 boards in a browser or CI [M46].
- **PX4 and ArduPilot** both have mature software-in-the-loop simulation [M47][M48].

### 2.3 Real-time kernels for microcontrollers

**FreeRTOS.** A small C kernel maintained by AWS, MIT-licensed, on 40+ MCU architectures [R1]. The kernel image is typically 4–9 KB [R2]. It offers tasks, queues, semaphores, stream/message buffers and task notifications, with fully static allocation possible; SMP has been in mainline since V11.0.0 (December 2023) [R3]. It is a kernel only: TCP/IP (FreeRTOS-Plus-TCP), filesystems and drivers come from add-ons or chip vendors. The open-source kernel is not certified; **SAFERTOS**, a paid, redesigned kernel on the same model, is pre-certified by TÜV SÜD to IEC 61508 SIL 3 and ISO 26262 ASIL D, per processor and compiler combination [R4]. micro-ROS supports it, and its FreeRTOS examples include the Crazyflie 2.1 drone [R5].
*Strengths:* tiny, permissive, runs everywhere, paid certification path. *Weaknesses:* no driver model or networking of its own; ecosystem fragmented by vendor.

**ESP-IDF (ESP32).** Espressif's Apache-2.0 SDK, built on "ESP-IDF FreeRTOS" (FreeRTOS 10.5.1 with dual-core SMP changes) [R6]. The classic ESP32 has 520 KB SRAM and one or two Xtensa LX6 cores at 240 MHz [R7]; the ESP32-S3 has two LX7 cores, 512 KB SRAM and vector instructions for ML [R8]; the ESP32-C6 is RISC-V with Wi-Fi 6 and 802.15.4 [R9]; the ESP32-P4 runs dual RISC-V cores at up to 400 MHz with 768 KB SRAM and no radio [R10]. Integrated Wi-Fi/BLE and very low cost make it the default hobby and IoT robot controller; micro-ROS has official ESP32 ports. No safety certification.

**Zephyr.** A Linux Foundation RTOS under Apache-2.0, written in C with C++ support, configured with Kconfig and devicetree and built with CMake and `west` [R11]. It covers about a dozen architectures (Arm Cortex-M/R/A, RISC-V, Xtensa, x86, ARC, SPARC and others) and 1,200+ boards, and runs in as little as 8 KB [R11][R12]. Its scheduler has preemptive and cooperative threads, EDF, meta-IRQs and SMP; it ships IPv4/IPv6, BSD sockets, TLS, MQTT, CoAP, BLE and OpenThread [R11]. It is **not certified yet**: the project targets IEC 61508 SIL 3 (Route 3s) for a kernel subset, with ISO 26262 to follow [R13]. micro-ROS integrates as a Zephyr module [R14].
*Strengths:* vendor-neutral governance, the widest modern driver base, built-in networking, MCUboot, simulation targets. *Weaknesses:* steep learning curve (devicetree, Kconfig, west); certification still pending.

**Apache NuttX.** A POSIX-compliant RTOS (Apache-2.0, C) for 8- to 64-bit MCUs, on 15+ architectures and 300+ boards [R15]. Scheduling is FIFO, round-robin or sporadic with priority inheritance; simple applications fit in about 32 KB, rich builds about 64–100 KB [R16]. It has a full network stack, many filesystems, and POSIX message queues. Its best-known robotics user is **PX4**, which runs on NuttX on flight controllers [R17]; Sony, Xiaomi and Samsung also ship it [R15]. No safety certification found.
*Strengths:* Linux-like POSIX API makes porting easy; proven on drones. *Weaknesses:* smaller ecosystem than Zephyr; no certification.

**ChibiOS.** An RTOS plus HAL (RT and NIL kernels), mixing GPLv3 and Apache-2.0 components with commercial options [R18]. The kernel is about 1.2–5.5 KB on STM32, with context switches around 1.2 µs at 72 MHz (secondary source) [R19]. Its main robotics user is **ArduPilot**, whose STM32 flight controllers run on ChibiOS [R20].
*Strengths:* very small and fast, excellent STM32 HAL. *Weaknesses:* GPL kernel for closed products, small team, mostly STM32.

### 2.4 Real-time and embedded OSes for larger processors

**RTEMS.** An open-source RTOS with POSIX, Classic and Ada APIs, on 18 architectures and about 200 BSPs, with SMP and a FreeBSD-derived network stack [R21]. It is relicensing from GPL-with-exception to BSD-2-Clause [R22]. It is the space community's open RTOS: ESA publishes a free **RTEMS SMP qualification data package** to ECSS-E-ST-40C/Q-ST-80C for the GR712RC and GR740 LEON processors, extended in November 2025 to the GR765 [R23], and NASA's Nancy Grace Roman Space Telescope runs RTEMS on three GR740s [R21].
*Strengths:* space heritage, free qualification data. *Weaknesses:* niche outside space; no micro-ROS or ROS tooling.

**VxWorks.** Wind River's proprietary hard real-time OS (VxWorks 7), on Arm, Power, Intel and RISC-V with 100+ BSPs, supporting C, C++17 and Rust [R24][R25]. Its paid Cert editions carry vendor-stated evidence for DO-178C DAL A, IEC 61508 SIL 3 and ISO 26262 ASIL D [R24][R26]. It runs Mars 2020 (Perseverance) and **KUKA industrial robots** [R24][R27]. ROS 2 runs on it through a Wind River Labs build kit that is not part of the product [R28].
*Strengths:* deepest certification and aerospace pedigree. *Weaknesses:* expensive closed licence; ROS 2 support unofficial.

**QNX.** BlackBerry's commercial POSIX microkernel OS, now QNX SDP 8.0, in more than 275 million vehicles [R29]. **QNX OS for Safety 8.0** is certified by TÜV Rheinland to ISO 26262 ASIL D, IEC 61508 SIL 3 and IEC 62304 Class C [R30]. A free non-commercial licence exists, with Raspberry Pi 4/5 images [R29][R31], and QNX says ROS and ROS 2 run on it, targeting AMRs, manipulators and surgical robots [R32].
*Strengths:* microkernel isolation plus real certificates. *Weaknesses:* cost; closed source; free licence excludes commercial use.

**Linux with PREEMPT_RT.** Real-time preemption was merged into mainline in September 2024; **Linux 6.12** is the first release with built-in RT on x86-64, ARM64 and RISC-V, and 32-bit ARM followed in Linux 7.1 [R33][R34]. It is GPL-2.0 C, soft-to-firm real-time, not certified. Latency depends on hardware and configuration: one ROS 2 study measured a worst case of 159 µs with RT against 13.4 ms without [R35]. It is the mainstream base for ROS 2 robots (Ubuntu's real-time kernel, Yocto's meta-ros) [R36].
*Strengths:* full ROS 2 stack, every driver, GPUs, huge ecosystem. *Weaknesses:* large footprint; no certified hard bounds.

### 2.5 Building robot Linux images

- **Yocto Project** builds custom distributions with BitBake; release 6.0 "Wrynose" (May 2026) is LTS to April 2030 with SBOM and CVE tooling, and **meta-ros** provides ROS 2 Humble, Jazzy, Kilted and Lyrical layers [R37][R38].
- **Buildroot** builds toolchain, kernel and rootfs simply (GPL-2.0), with a first LTS line (2025.02, supported to March 2028) [R39]; no official ROS layer was found.
- **Ubuntu Core** is an immutable, snap-based OS with transactional OTA updates, automatic rollback and up to 15 years of support; Canonical markets it for ROS robots and fleets [R40][R41].

### 2.6 Flight and space software

**NASA core Flight System (cFS).** A C flight-software framework from NASA Goddard, Apache-2.0, used on more than 40 NASA missions including the Roman Space Telescope, and chosen for Lunar Gateway [S1][S2]. It is layered as cFE (core services), OSAL (OS abstraction) and PSP (platform support). The cFE services are Executive, Software Bus (publish/subscribe on CCSDS message IDs through "pipes"), Event, Table, Time and File services [S3]. It runs on Linux, RTEMS, VxWorks and, recently, QNX 8.0 [S1][S2]. Version 7.0.0 "Draco" shipped in January 2026; 7.0.1 is the latest stable [S4]. Fault management comes from apps: **Health & Safety** (application and event monitoring, hardware watchdog servicing, CPU aliveness), **Limit Checker** (telemetry thresholds that trigger stored response sequences), **Stored Command**, **CheckSum** (memory integrity) and Memory Dwell [S5][S6][S7]. Goddard says its test framework produces the artefacts for NASA Class A software under NPR 7150.2D [S2].
*Strengths:* the broadest flight heritage of any open framework; a rich app catalogue. *Weaknesses:* C only; the GitHub bundle is a demo, "not to be flown as is" [S1]; heavyweight for small robots.

**F Prime (F´).** JPL's component-based **C++** framework for CubeSats, SmallSats and instruments, Apache-2.0 [S8]. Components with typed ports are wired into a topology described in the **FPP** modelling language, which generates much of the code [S8]. Its coding rules forbid dynamic allocation after initialisation (the v3.1 guide names C++11), and later versions of the guide add `-fno-exceptions` and avoid templates, the STL and RTTI [S9]. Recent releases (v4.3–v4.4, 2025–2026) added CFDP, AOS framing and AES-256-GCM for SDLS; it supports CCSDS Space Packets, TM/TC/AOS data links and CFDP [S10][S11]. It flew on the **Ingenuity Mars helicopter** (Linux on a Snapdragon 801, F´ on top), ISS-RapidScat and Lunar Flashlight [S12][S13]. Supported targets include Linux, VxWorks 7 and Zephyr (Pi Pico, PyCubed, Teensy 4.1), with bare-metal ports in development [S14].
*Strengths:* C++, small, modern tooling, real Mars heritage. *Weaknesses:* smaller app ecosystem than cFS; LEON/RTEMS ports not yet official [S14].

**PX4.** BSD-3-Clause autopilot hosted by the Dronecode Foundation [S15]. It runs on NuttX on flight controllers, or as one process on Linux, with modules talking over **uORB**, an internal publish/subscribe bus [S16]. Since v1.14 a **uXRCE-DDS** client exposes uORB topics to ROS 2 through an agent on the companion computer, supporting ROS 2 Humble through Lyrical [S17]. Failsafes cover battery, RC and data-link loss, geofence and flight time, escalating from warning to flight termination [S18]. Older Pixhawk boards cap builds at 1–2 MB flash with 256 KB RAM [S19].

**ArduPilot.** GPL-3.0 autopilot for copters, planes, rovers and boats [S20]. Its hardware abstraction (AP_HAL) runs on **ChibiOS** on STM32 flight controllers, on Linux, and on ESP32 [S21]. It speaks MAVLink and has a DDS interface (AP_DDS through Micro XRCE-DDS) that currently supports ROS 2 Humble only [S22]. Failsafes include radio, battery, GCS, EKF, vibration and an independent watchdog [S23].

**seL4.** A formally verified, high-performance microkernel, written in C with a little assembly [S24][S25]. Functional correctness is proved for Arm, AArch64, RISC-V 64 and x86-64 configurations; integrity and confidentiality on Arm, AArch64 and RISC-V; and binary correctness on 32-bit Arm [S26]. The mixed-criticality (MCS) extension adds scheduling contexts with budgets and periods; its proof was completed on RISC-V in June 2026 [S27][S28]. The kernel is GPLv2 and user-level code is BSD [S29]. The **Microkit** SDK builds static systems of protection domains and channels, and **LionsOS** builds a modular embedded OS on top [S30][S31]. Users include the DARPA HACMS Boeing Unmanned Little Bird, where a red team could not disrupt flight, and NIO's SkyOS-M in cars [S32].
*Strengths:* the strongest isolation guarantees available. *Weaknesses:* everything above the kernel (drivers, networking, filesystems) must be built or reused in user space; small ecosystem; proofs cover specific configurations only.

**Other space software.** The **CubeSat Space Protocol** (libcsp, MIT) is a small network protocol for satellite buses on FreeRTOS, Zephyr and Linux [S33]. **KubOS**, an earlier open satellite stack, now appears inactive [S34]. CubeSats increasingly fly commercial parts: **GASPACS** flew a Raspberry Pi Zero W with an external watchdog microcontroller that power-cycled it after 5 seconds of silence [S35][S36].

### 2.7 Space-specific techniques (what any Space variant must do)

- **Radiation:** total ionising dose (TID) degrades parts over time; single-event upsets (SEU) flip bits; single-event latch-up (SEL) can destroy a part unless power is cut quickly [S37]. Missions either buy rad-hard parts or use "careful COTS" with proven tolerance [S37][S38].
- **Rad-hard and rad-tolerant processors:** GR712RC (dual LEON3FT, 300 krad), GR740 (quad LEON4FT, 250 MHz), SAMV71Q21RT (rad-tolerant Cortex-M7, 300 MHz, 384 KB SRAM), RT PolarFire SoC (RISC-V with upset-immune FPGA configuration) [S39][S40][S41][S42].
- **FDIR:** contain, detect, isolate, diagnose, respond and recover, with escalating responses ending in a safe mode that is power-positive and commandable [S43].
- **Watchdogs, TMR, scrubbing, EDAC:** hardware watchdogs serviced by a health task; TMR and configuration scrubbing for FPGA logic; EDAC memory (the GR740 board uses EDAC-protected SDRAM) and software checksums of critical memory [S5][S44][S45][S46].
- **Standards:** ECSS-E-ST-40C Rev.1 (software) and ECSS-Q-ST-80C Rev.2 (product assurance) were updated in April 2025 [S47]; the ECSS **Packet Utilisation Standard** (ECSS-E-ST-70-41C) defines standard telecommand and telemetry services [S48]. NASA classifies software under NPR 7150.2D, Class A being human-rated [S49].

| CCSDS protocol | Blue book | Use |
| --- | --- | --- |
| Space Packet Protocol | 133.0-B-2 | Application-level packets for TM and TC [S50] |
| TM Space Data Link | 132.0-B-3 | Downlink framing [S51] |
| TC Space Data Link | 232.0-B-4 | Uplink framing [S52] |
| AOS Space Data Link | 732.0-B-5 | High-rate links [S53] |
| Unified Space Data Link (USLP) | 732.1-B-3 | Successor that unifies TM/TC/AOS [S54] |
| Space Data Link Security (SDLS) | 355.0-B-2 | Authentication and encryption of frames [S55] |
| CFDP | 727.0-B-5 | Reliable file transfer [S56] |
| Proximity-1 | 211.0-B-5 | Short-range links, such as orbiter to lander [S57] |

### 2.8 What the survey means for us

- **Kernels are a solved problem at every tier.** Zephyr and NuttX on microcontrollers, Linux with mainline PREEMPT_RT on application processors, RTEMS and VxWorks in space, QNX and SAFERTOS where certificates are needed, seL4 where proofs are needed. Each has thousands of drivers and years of field use that a new kernel would need to repeat.
- **Middleware is converging on ROS 2 types plus a choice of transport** (DDS, XRCE-DDS for MCUs, and now Zenoh). An OS family that speaks ROS 2 types natively gets the whole ROS ecosystem for free.
- **Flight frameworks already solved determinism and FDIR** (cFS's Health & Safety and Limit Checker, F´'s rate groups and CCSDS stack). A Space variant should be built on them, not beside them.
- **The gap is above the kernel.** No surveyed system gives a robot a uniform, code-enforced policy for who may trigger which action, a tamper-evident record of what it did, and verification that targets exist and actions took effect, from microcontroller to fleet. Nor does any treat an AI assistant as an untrusted proposer whose output must pass those checks. AIRUX already does this on a desktop; that is the contribution a new project can make.

## 3. The proposal: one framework, five variants, no new kernel

The project is named **AIROX-R** (chosen on 6 December 2026). Its variants are **AIROX-R Nano, Edge, Server, Space and Air**, plus a later **Safe** variant.

### 3.1 The central decision: build a platform, not a kernel

The survey shows that the hard, slow parts of an OS (schedulers, memory protection, thousands of drivers, network stacks, certification evidence) already exist under permissive licences: Zephyr, NuttX and FreeRTOS on microcontrollers, Linux with PREEMPT_RT on application processors, RTEMS for qualified space use, and seL4 where proofs matter. What does **not** exist is a single, coherent layer that runs on all of them and gives a robot:

- one typed message bus and API from an ESP32 to a server, compatible with ROS 2;
- a permission broker and tamper-evident action log enforced in code on every tier;
- a grounding guard, so any AI assistant only acts on things that exist and reads back the new state;
- health monitoring, watchdogs and fault handling as standard services rather than per-project code;
- signed images, OTA updates with rollback, and a fleet view.

So the recommendation is that AIROX-R is a **distribution plus a C++ framework**, in the same way AIRUX is Debian plus AIRA. The framework (called **Core** below) is the product. Each variant is Core on a reused kernel, with a board support package and a default configuration. A kernel of our own is not on the roadmap; section 7 explains why and where the one exception (an seL4-based safety variant) might fit later.

### 3.2 Layers

The same five layers appear in every variant. Only the bottom two change.

| Layer | What it holds | Shared across variants? |
| --- | --- | --- |
| 5. Apps | Robot behaviours, mission logic, user apps | Yes: source-portable through the Core API |
| 4. Assistant | AIRA-R: LLM agents, grounding guard, memory vault, swarm, load controller | Edge and Server only (ground segment for Space) |
| 3. Core services | Message bus, permission broker, action log, health/FDIR, parameter store, time sync, update agent | Yes: same C++ code, sized by Kconfig |
| 2. Platform abstraction (PAL) | Threads, mutexes, timers, clocks, sockets, flash, watchdog, GPIO/PWM/CAN/I2C/SPI through the kernel's own driver model | One implementation per kernel |
| 1. Kernel and drivers | Zephyr, Linux (PREEMPT_RT), RTEMS, NuttX via PX4, later seL4 | Reused, never forked |

The PAL is deliberately thin. On Zephyr it wraps `k_thread`, `k_msgq` and the devicetree driver API; on Linux it wraps POSIX threads, `SCHED_FIFO`, `timerfd` and the kernel's GPIO/CAN/IIO interfaces; on RTEMS it uses the POSIX/Classic API. This is the same idea as F Prime's OS abstraction and NASA cFS's OSAL, and we should read both before writing ours.

### 3.3 Common message bus and API

**Recommendation: Zenoh as the cross-tier transport, ROS 2 message types as the data model, CDR as the wire encoding.**

- Zenoh has a full implementation for Linux and servers and **zenoh-pico**, a C implementation for microcontrollers (Zephyr, FreeRTOS, ESP-IDF, Arduino, Pico) in under 50 KB, dual-licensed EPL-2.0/Apache-2.0 [M18][M19]. One protocol then spans MCU, robot computer and cloud, including routing across networks, which DDS does poorly outside a LAN.
- **rmw_zenoh** is a Tier 1 middleware in ROS 2 Lyrical (Fast DDS remains the default) [M4][M5]. If Core publishes on Zenoh following rmw_zenoh's conventions (key expressions, liveliness tokens, CDR-encoded ROS 2 message types), ROS 2 nodes running rmw_zenoh should see Core's topics as native ROS 2 topics with no bridge process. That compatibility is the design's biggest assumption, so Phase 1 must prove it with a real ROS 2 node. For ROS 2 systems on DDS, `zenoh-bridge-ros2dds` covers the gap.
- **Why not micro-ROS as the default?** It is the standard ROS 2 path on MCUs, but it needs an XRCE-DDS agent process on a host for every MCU link, it is ROS-specific rather than fleet-wide, and its own README says it is not yet production-ready [M11]. Core keeps it as a second transport behind the same bus interface.
- Messages are defined in ROS 2 `.msg`/`.srv`/`.action` IDL. A code generator emits C++ types in two flavours: standard containers on Linux, fixed-capacity containers (ETL-style `etl::vector<T,N>`, `std::array`) on Nano and Space, so no heap is needed on microcontrollers.
- On one Linux machine, large data (camera frames, point clouds) goes through shared memory with zero copy (Zenoh's shared-memory transport or iceoryx2), not through the network stack.

The **Core API** is small and the same on every tier:

```cpp
// Same source on Nano (Zephyr), Edge (Linux) and Server.
core::Node node{"wheel_controller"};

auto pub = node.publisher<geometry_msgs::Twist>("odom/twist", core::Qos::sensor());
auto sub = node.subscribe<geometry_msgs::Twist>("cmd_vel", core::Qos::control(),
    [&](const geometry_msgs::Twist& cmd) { motors.set(cmd); });

// Every action goes through the broker; it returns a typed result, never throws.
auto r = node.act(actions::MotorEnable{.axis = 0},   // declared ActionClass::Actuate
                  core::Reason{"teleop request"});
if (!r) node.log().warn("denied: {}", r.error());    // denial is logged by the broker
```

Services, actions (long-running goals with feedback), parameters and a periodic-task API (`node.every(10ms, ...)`, mapped to a real-time thread or a Zephyr work queue) complete it. Apps written against this API compile for any variant whose Kconfig enables the features they use; the build fails, rather than the robot, when an app needs something the variant does not have.

### 3.4 Architecture diagram

<!--ASCII-START-->
The diagram on the published page shows the layers above for each tier and the bus running across them. In text form:

```
            Server (fleet / cloud)          Edge (robot computer)             Nano (MCU)            Space (OBC)
 Apps       fleet apps, dashboards          behaviours, navigation            control loops         mission apps (F´ components)
 Assistant  AIRA-R full: 9B-27B, many slots AIRA-R lite: 0.8-4B, 1-2 slots       —                     — (ground segment only)
 Core       broker · log · bus · health · update · params (same C++ code, sized by Kconfig) ───────────────────────────────
 PAL        Linux PAL                       Linux PAL                         Zephyr PAL            RTEMS / Zephyr PAL
 Kernel     Linux (Debian)                  Linux PREEMPT_RT (Debian/Yocto)   Zephyr (or FreeRTOS)  RTEMS or Zephyr
              ▲                                ▲      ▲                          ▲                     ▲
              └──── Zenoh over TCP/QUIC ───────┘      └── zenoh-pico over UART/UDP/CAN ──┘        CCSDS via radio ↔ ground
                                                ROS 2 nodes join through rmw_zenoh
```
<!--ASCII-END-->

## 4. The variants

### 4.1 Nano: ESP32 and other microcontrollers

**Kernel: Zephyr, not our own.** Reasons:

1. Zephyr supports the ESP32 family (ESP32, S2, S3, C3, C6, and newer parts arriving), plus STM32, nRF, RP2040/RP2350, NXP and hundreds of other boards, with the drivers already written. A kernel of our own would start with zero drivers, and the brief says not to write them.
2. Zephyr already has what Nano needs: Kconfig, devicetree, a real-time preemptive scheduler, memory protection on MPU parts, MCUboot integration for signed images and rollback, networking (IPv4/6, Wi-Fi, BLE, CAN), and a native simulator target (`native_sim`) plus QEMU and Renode support for CI.
3. Licence: Apache-2.0, same as our recommendation, so no friction.
4. Zephyr has an active IEC 61508 safety-certification effort for a defined subset, which keeps a path open to a Safe variant.

**FreeRTOS/ESP-IDF as a secondary port.** Many ESP32 users live in ESP-IDF, and Espressif's own Wi-Fi/BLE stacks and tooling are more mature there. Because Core talks to the kernel only through the PAL, an ESP-IDF PAL (FreeRTOS underneath) is a few thousand lines, not a new OS. Ship Zephyr first; add the ESP-IDF port when someone needs it.

**Footprint target:** Core plus kernel plus zenoh-pico in **≤ 128 KB RAM and ≤ 512 KB flash** for a typical node (two or three topics, broker, log, health), leaving most of an ESP32's ~520 KB SRAM for the app. A "micro" profile without networking (UART link to an Edge computer) should fit in **≤ 32 KB RAM** on a Cortex-M0+/M4.

**Real-time class:** hard real-time for control loops on the MCU (fixed-priority preemptive, deterministic ISR latency in the microsecond range on Cortex-M; verify per board). No dynamic allocation after initialisation.

**Hardware:** ESP32-S3 and ESP32-C6 first (cheap, Wi-Fi, widely available), then STM32 (F4/H7), Raspberry Pi RP2040/RP2350, Nordic nRF52/53.

**Toolchain:** Zephyr SDK (GCC for Arm, Xtensa and RISC-V), `west`, CMake, Kconfig; C++17 or C++20 with `-fno-exceptions -fno-rtti`. Note that Zephyr defaults to C++11 with a minimal C++ library and does not support `std::thread` or `std::mutex`; Core selects a newer standard and libstdc++ through Kconfig and gets threads and locks from the PAL, never from the standard library [T5].

**AIRUX features on Nano:** permission broker (yes, scaled down), action log (yes, ring buffer in flash with hash chain), grounding (only the deterministic parts: entity check against the devicetree and read-back of actuator state), health and watchdog (yes). No LLM, no memory vault, no swarm, no load controller beyond a degradation manager that sheds non-critical tasks.

### 4.2 Edge: Raspberry Pi and other single-board computers

**Kernel: Linux with PREEMPT_RT** (now in mainline). Distribution: **Ubuntu 26.04 LTS** for developer images, because it is Tier 1 for ROS 2 Lyrical and ships its real-time kernel free [M4][M32]. **Debian 13** (AIRUX's base, so AIRA's code carries over unchanged) is a supported alternative, but it is only Tier 3 for ROS 2, so ROS packages there are community-built. A **Yocto layer** (`meta-airox-r`, alongside meta-ros and meta-rauc) builds production images that need to be reproducible, minimal and A/B-updatable.

**Footprint target:** minimal image ≤ 512 MB storage and ≤ 256 MB RAM without the assistant; with AIRA-R lite, 4–8 GB RAM total.

**Real-time class:** soft to firm real-time. PREEMPT_RT brings worst-case latencies to tens of microseconds on well-behaved hardware, good enough for 1 kHz `ros2_control` loops on many arms and bases. Hard-real-time motor control still belongs on a Nano MCU attached to the Edge board; this split (Linux brain, MCU spinal cord) is how most serious robots are built.

**Hardware:** Raspberry Pi 5 (and CM5), Raspberry Pi 4, NVIDIA Jetson Orin Nano/NX (Ubuntu-based JetPack; support it as a target of the Yocto layer or as a package set on JetPack), Rockchip RK3588 boards, any x86 mini PC.

**Toolchain:** the distribution's GCC or Clang in C++20 mode (ROS 2 Lyrical itself requires C++20 [M4]; GCC 16 makes C++20 the default [T7]), CMake, colcon for ROS 2 packages, Debian packaging or BitBake.

**AIRUX features on Edge:** almost all of them. AIRA-R lite with a small Qwen model through llama.cpp (on a Pi 5 CPU, measured figures are about 25 tokens/s for a 0.6B model and about 10 for 1.5B, falling to about 5 for 3B, so 0.8B–2B is the interactive sweet spot; a Jetson Orin Nano Super runs 3–4B models several times faster; Qwen3.5 comes in 0.8B, 2B, 4B and 9B sizes, and the Raspberry Pi AI HAT+ 2 does not beat the Pi 5's own CPU on most LLMs) [T20][T21][T22][T23][T34], the full grounding guard, the permission broker with on-device voice or touchscreen confirmation, the memory vault (SQLCipher), multiple agents sharing one model through llama-server slots (1–2 on a Pi 5), the worker swarm, and the load controller, which on a Pi matters most for thermals: it must throttle the LLM, never the control loop.

### 4.3 Server: fleet and cloud backend

**Kernel:** stock Linux; Debian 13 as the base (or containers on any Kubernetes distribution).

**What it runs:** the fleet manager (inventory, health, logs, maps), the update server (signed images, staged rollouts, rollback), the full AIRA-R with a large model tier (9B on a 16 GB GPU class machine, 27B and up on 24 GB+), a Zenoh router mesh, the pheromone board extended to fleet task allocation, simulation workers (Gazebo/MuJoCo) for testing updates before rollout, and a ROS 2 gateway.

**Real-time class:** none required; it must never sit inside a robot's control loop. If the link drops, robots continue safely on their own (a design rule, enforced by a heartbeat timeout in Core that drops the robot into a safe state).

**Footprint:** whatever the fleet size needs; a single-node install should run on one developer workstation.

**AIRUX features:** all of them at full scale. The load controller adds and removes model slots as in AIRUX; the swarm schedules non-model jobs (log indexing, map merging, simulation runs).

### 4.4 Space: satellites, CubeSats and space technology

Space is the variant where "reuse, don't reinvent" matters most, because flight heritage and qualification evidence take years and cannot be generated by writing code.

**Recommendation:** build the Space variant **on F Prime (F´)**, not as a competitor to it: F´ on **Zephyr** for microcontroller-class CubeSat OBCs, F´ on **Linux** for payload and Ingenuity-style computers, and a **cFS + RTEMS** profile for LEON-class missions that need ESA's RTEMS qualification data.

- F´ is C++, Apache-2.0, component-based, and flew on the Ingenuity Mars helicopter (on Linux). It officially supports Linux, VxWorks 7 and Zephyr today; its LEON/RTEMS ports are not started [S14]. Its component/port model maps cleanly onto Core's nodes and topics. Core's broker, log and Zenoh bridge become F´ components; F´ keeps the flight-proven rate groups, sequencing, telemetry and commanding.
- cFS is the other strong option (C, Apache-2.0, 40+ NASA missions, RTEMS/VxWorks/Linux/QNX). It is the better choice for a team that wants NASA Goddard's app ecosystem (Health & Safety, Limit Checker, Stored Command, CheckSum) or a qualified RTEMS on GR712RC/GR740. We should ship Core as a cFS app too, so Space users can pick either; F´ is the default because it is C++ and fits Core's model most directly.

**What the Space variant adds to Core:**

| Concern | Design |
| --- | --- |
| Radiation (SEU, SEL, TID) | Assume single-event upsets will happen. Use ECC/EDAC memory where the part has it; for COTS CubeSat parts, add software protection below. Latch-up protection is a hardware job (current-limited power switches with fast cut-off); software monitors and power-cycles. |
| Watchdogs | Three levels: a task-level software watchdog in Core (each periodic task must check in), the processor's internal watchdog, and an external hardware watchdog on a separate supervisor MCU that power-cycles the OBC. |
| FDIR | A table-driven FDIR service: monitors (limits, persistence counts, staleness), a fault-response table (log, retry, reset component, switch to redundant unit, enter safe mode), all as ground-editable tables with checksums. Same idea as cFS Limit Checker plus Stored Command, and F´'s health component. |
| TMR | Critical state (mode, configuration, time, counters) stored three times in separate memory regions with majority voting on read and correction on mismatch. Optional software TMR of critical computations (run three times, vote). Hardware TMR (in FPGA fabric) is out of scope for us; we document how to integrate it. |
| Memory scrubbing | A low-priority scrubber task walks ECC-protected memory to correct single-bit errors before they accumulate; checksums over code and tables in non-volatile memory, with golden copies and reload on mismatch. |
| Deterministic scheduling | Rate-group scheduling (F´ style): fixed-rate groups driven by a hardware timer, every component's worst-case run time measured, no dynamic allocation after init, no unbounded loops. Overruns are faults, reported to FDIR. |
| Safe mode | A minimal mode that keeps power, thermal, attitude (sun-pointing) and the radio alive, entered automatically on serious faults; exits only on ground command. |
| Boot | Multiple images (golden, primary, update) with signed headers and a boot counter; a failed boot falls back to golden. |
| CCSDS | Space Packet Protocol for telemetry and telecommand, TC/TM (or USLP) data link framing, SDLS for link security, CFDP for file transfer. Use existing open implementations where they exist (F´ ships CCSDS framing; cFS has CF for CFDP). Optionally ECSS PUS services for European missions. |

**Footprint target:** OBC software ≤ 2 MB flash, ≤ 1 MB RAM on a Cortex-M7 class OBC; larger on LEON/Zynq.

**Real-time class:** hard real-time, deterministic, with WCET analysis of critical rate groups.

**Hardware:** CubeSat OBCs on Cortex-M7 (e.g. SAMV71-based), Gaisler LEON3/4 (GR712RC), Xilinx Zynq (with Linux on the payload side), and Raspberry Pi Compute Modules for low-cost payload computers (they have flown on CubeSats, with shielding and resets).

**AIRUX features:** permission broker and action log map directly onto space practice: hazardous commands are already "arm, then execute", and every command is logged. Grounding maps onto command validation: reject commands that reference components, tables or files that do not exist, and verify by telemetry read-back. **No LLM in the flight software.** An assistant belongs in the ground segment, where it helps an operator build command sequences that then pass the same validation, and where a mistake can be caught before uplink.

**Toolchain:** RTEMS Source Builder toolchains or the Zephyr SDK; F´'s `fprime-util` and FPP; CMake; Renode and QEMU for software-in-the-loop with fault injection (bit flips, stuck sensors, lost frames).

### 4.5 Air: drones and UAVs (recommended, as an integration variant)

**Recommendation: do not write a flight stack.** PX4 and ArduPilot are mature, flown on millions of vehicles, and specialise in estimation and control that we cannot match. The Air variant is an **Edge image for the companion computer** plus integration:

- PX4: talk to it over its uXRCE-DDS bridge, which exposes uORB topics as ROS 2 topics for Humble through Lyrical [S17]; Core reaches them through a DDS bridge or a ROS 2 node on rmw_zenoh.
- ArduPilot: MAVLink (its DDS interface supports only ROS 2 Humble so far [S22]). ArduPilot is GPLv3, so integrate across a process or wire boundary only, never by linking.
- Core's broker gates every flight action the companion requests (arm, take off, change mode, waypoint upload) and enforces a geofence and altitude limit in code, in addition to the autopilot's own failsafes. AIRA-R on the companion computer can plan missions by voice, but the autopilot keeps final authority.

Hardware: Pixhawk-family flight controllers with a Raspberry Pi 5 or Jetson companion. Footprint and real-time class: as Edge; the hard real-time loop stays in the autopilot.

### 4.6 Safe: industrial and automotive with certification (later, only with a partner)

A certified product needs a certified kernel, a qualified toolchain, a safety case, and an assessor (TÜV, exida and others). That is money and organisation, not code. The honest path:

- Keep Core's Nano/Space subset to **MISRA C++:2023** from the start, with requirements traced to tests, so it is *certifiable* later.
- When a partner needs certification, port the PAL to a kernel that already has the certificate: SAFERTOS, QNX OS for Safety, Zephyr's certified subset when available, or an seL4-based system.
- Whatever the kernel, the certified part should be a **separate safety channel** (a safety PLC, a safety MCU or a certified RTOS partition) that can stop the robot regardless of what Linux, ROS 2 or the assistant do. This is the usual pattern in certified robots today, and it matches Core's rule that the LLM is never the last line of defence.
- **seL4** is the most interesting long-term base for a Safe variant: a formally verified microkernel, with the seL4 Microkit making static systems simpler. A research prototype (Core PAL on Microkit, one control component isolated from an untrusted Linux VM running the assistant) is a good year-two experiment, not an MVP item.

### 4.7 Variants left out

- **Medical** (IEC 62304, ISO 14971, FDA/MDR): regulatory work dominates and the users are few. Leave it out; nothing in Core prevents a company from taking it there.
- **A separate "Sim" variant:** not needed as a product, because every variant must build for simulation anyway (Zephyr `native_sim`, Linux containers, Renode). Treat simulation as a build target of every variant.
- **Humanoid / manipulation:** not an OS variant; it is an Edge configuration with `ros2_control`, PREEMPT_RT and Nano joint controllers.

## 5. AIRUX features at each tier

| AIRUX feature | Nano (MCU) | Edge (SBC) | Server (fleet) | Space (OBC) | Air (companion) |
| --- | --- | --- | --- | --- | --- |
| Local AI assistant (LLM) | No. 520 KB is far too small. TinyML only (keyword spotting, anomaly detection) with ESP-DL on the S3/P4 [T35] | Yes, small model (0.8–2B on a Pi 5, up to 4B on a Jetson), 4-bit, through llama.cpp | Yes, full tiers 9B–27B+ | No on the OBC. Yes in the ground segment | Yes, as Edge; autopilot keeps authority |
| Grounding: constrained tool calls | n/a (no LLM); commands are typed messages, which is the same guarantee | Yes, grammar-constrained output in llama.cpp (keep schemas simple: its JSON-schema support is a subset [T24]) | Yes | Typed telecommands with schema validation | Yes |
| Grounding: entity check | Yes: target device/handle must exist in devicetree and be ready | Yes | Yes, plus fleet inventory | Yes: component, table, file must exist | Yes |
| Grounding: read-back | Yes: actuator state read back after each command | Yes | Yes, through robot telemetry | Yes: telemetry verification, standard in ops | Yes |
| Reply checker | n/a | Yes | Yes | Ground segment | Yes |
| Permission broker (in code) | Yes, static table compiled in; confirmations arrive as signed tokens from a higher tier or a physical button | Yes, full | Yes, full, with per-user roles | Yes: arm/execute for hazardous commands | Yes, with geofence |
| Action log | Yes: flash ring buffer, hash-chained, uploaded when connected | Yes | Yes, fleet-wide and searchable | Yes: command history in telemetry | Yes |
| Memory vault | No (only encrypted config in flash) | Yes, SQLCipher, smaller quota | Yes, per user and per robot | No | Yes, as Edge |
| Multiple agents on one model | No | 1–2 slots | Many slots | No | 1 slot |
| Worker swarm and pheromone board | No | Yes, local jobs | Yes; also fleet task allocation across robots | No (deterministic) | Limited |
| Load controller | Degradation manager only (shed non-critical tasks) | Yes, thermal-aware; never throttles control loops | Yes, as in AIRUX | No: fixed schedule by design | Yes, as Edge |
| Routines (approved scripts) | Pre-built behaviours only | Yes, approved before install | Yes, fleet-wide rollout | Stored command sequences, uplinked and validated | Mission plans, approved |

The rule behind the table: **the LLM is never in a control loop and never the last line of defence.** It proposes; Core's broker, typed messages and read-back decide and verify. That is what lets the same safety story hold from an ESP32 to a satellite, where there is no LLM at all.

### 5.1 The permission broker, scaled down

Every action type is declared once, in the message IDL, with a class:

| Class | Examples | Nano behaviour | Edge/Server behaviour |
| --- | --- | --- | --- |
| Read | read sensor, get parameter | always allowed, rate-limited | always allowed, logged at debug level |
| Actuate (bounded) | set wheel speed within limits | allowed when armed and inside the safety envelope (speed, torque, workspace limits) | same, envelope set per robot |
| Configure | change a parameter, reboot a node | needs a signed token from a higher tier | needs confirmation from the user or a role |
| Hazardous | disable a limit, flash firmware, enable a high-power output | needs a signed token **and** a physical arm (button/switch) or two-step arm-execute | needs confirmation plus agreement (3 samples, 2 match) when the request came from an LLM |

On Nano the broker is a `constexpr` table and a function call, a few kilobytes of flash. Tokens are short Ed25519-signed messages naming the action, the target, a nonce and an expiry, so an MCU can check them without trusting the network.

## 6. Technology choices

### 6.1 Language: C++, with honest exceptions

C++ is the right main language for this project: it is the language of ROS 2, F´, PX4, Gazebo and llama.cpp; it runs on every target from Cortex-M0+ to servers; and with a disciplined subset it is predictable enough for real-time and flight code.

| Tier | Standard and subset |
| --- | --- |
| Nano, Space, Safe | **C++17 baseline, C++20 where the toolchain is solid** (concepts, `std::span`, `constexpr` improvements, designated initialisers). Freestanding style [T1]: `-fno-exceptions -fno-rtti`, no heap after init, no `iostream`, fixed-capacity containers (ETL), `std::expected`-style error returns (a small in-house `Result<T,E>` until C++23 is available), no recursion in critical paths. **MISRA C++:2023** (which targets C++17 and absorbs the AUTOSAR C++14 rules) as the coding guideline, checked with clang-tidy plus a MISRA checker [T2][T3][T4]. ESP-IDF already builds with exceptions and RTTI off by default [T6]. |
| Edge, Server | **C++20, moving to C++23** as GCC/Clang support settles. C++26 (with static reflection, useful for message code generation) is finished but not yet an ISO standard, so it waits [T8]. Exceptions allowed at the edges of the system (I/O, parsing), not inside real-time threads; RT threads follow the Nano rules. |
| Code generation | Messages, broker tables and FDIR tables generated from IDL/YAML with Python, so the C++ stays simple and checkable. |

Where **C** is better: kernel-adjacent code and drivers, because the kernels we reuse (Zephyr, Linux, RTEMS, NuttX) and their drivers are C. We do not rewrite them; the PAL calls them through a thin C++ wrapper. Also C for anything meant to be linked by cFS apps.

Where **Rust** is better: code that parses untrusted input and has no hard real-time need, especially the **update agent and manifest verifier**, network-facing services on Edge and Server, and the fleet backend. Memory-safety bugs in these parts become remote exploits; Rust removes that class; Android reports a far lower memory-safety vulnerability density in its Rust code than in C/C++ [T11]. Zenoh itself is written in Rust, iceoryx2 is Rust, and Rust support for ESP32 (esp-hal 1.0, though most drivers are still marked unstable) and for safety (Ferrocene, qualified to ISO 26262 ASIL D and IEC 61508 SIL 3) is real [T9][T10]. Mixing is fine as long as the boundary is a C ABI or a message, never shared ownership. Writing the whole project in Rust would cut us off from ROS 2's C++ ecosystem, F´ and llama.cpp, so it is the right tool for selected components, not for everything.

### 6.2 Build system

- **CMake** everywhere, with **CMake presets** [T26] per variant and board (`cmake --preset nano-esp32s3`, `cmake --preset edge-rpi5`).
- **Kconfig** for feature selection, using `kconfiglib` (the Python implementation Zephyr uses) [T25]. One `Kconfig` tree for Core; each variant ships `defconfig` files. On Nano the Core Kconfig is simply part of the Zephyr build (Core is a **Zephyr module**, built with `west` and sysbuild, which also builds MCUboot).
- **Yocto layer** for Edge production images; **Debian packages** for developer images and Server; a **colcon** package for ROS 2 users.
- Reproducible builds and an SBOM (SPDX or CycloneDX) generated for every image.

### 6.3 Testing and simulation

| Level | Tools |
| --- | --- |
| Unit | GoogleTest on host; Zephyr ztest for on-target tests; property tests for the broker and FDIR tables |
| Nano without hardware | Zephyr `native_sim`; Espressif's QEMU fork (ESP32, S3, C3; no Wi-Fi) [M45]; Renode, which added ESP32/S3 in November 2026 (Zephyr boots; no Wi-Fi or BLE models yet) [M44]; Wokwi for quick board-level checks [M46] |
| Robot behaviour | MuJoCo 4.x and Gazebo Jetty (the Lyrical pairing) through ROS 2; the same Core apps run against the simulator [M41][M42]. Isaac Sim needs a 16 GB RTX 4080 or better, which rules out most laptops [M43] |
| Drones | PX4 and ArduPilot SITL |
| Space | Renode/QEMU with fault injection (bit flips, stuck sensors, dropped frames, watchdog starvation); F´ GDS for ground testing |
| Hardware-in-the-loop | A rig with an ESP32-S3, a Pi 5, a motor driver and an encoder; CI flashes it and runs scripted scenarios |
| Assistant | AIRUX's own method: `commands.yaml` and `traps.yaml` suites, extended with robot traps (missing joints, stale sensors, out-of-envelope requests) |

### 6.4 Security

- **Secure boot on every tier.** Nano: MCUboot with signed images, plus ESP32 Secure Boot v2 and flash encryption on ESP32 parts [T13]. Edge: UEFI Secure Boot on x86, U-Boot verified boot (signed FIT images) on Pi-class boards, where the hardware allows it [T14].
- **OTA with rollback.** Nano: MCUboot with swap-move (the mode Zephyr prefers), test boots that revert unless the new image confirms itself, and downgrade prevention [T12]. Edge: RAUC (LGPL-2.1, A/B or A/recovery, with a maintained meta-rauc Yocto layer) as the default; Mender (Apache-2.0 client) or OSTree are alternatives [T15][T16]. Server-side update metadata follows **TUF**, and **Uptane** ideas for multi-ECU robots (a robot is a vehicle with many ECUs) [T17].
- **Signed everything:** images, update manifests, broker tokens and routines. Keys in hardware where available (ESP32 eFuse, TPM 2.0, secure elements).
- **Transport security:** TLS/mTLS for Zenoh between robots and servers; ROS 2 interop via SROS2 where DDS is used.
- **Regulation:** the EU Cyber Resilience Act (Regulation 2024/2847) has required manufacturers to report actively exploited vulnerabilities since 11 September 2026 and applies in full from 11 December 2027 [T18]. Free software is covered only when supplied in a commercial activity; a foundation-style "open-source steward" has a light regime (a security policy, vulnerability handling, cooperation with authorities), but any company shipping robots on this OS is a manufacturer with full obligations [T19]. So the project should publish a security policy, signed releases and SBOMs (SPDX or CycloneDX) from day one.

### 6.5 Licence

**Apache-2.0.** Reasons: it includes an explicit patent grant that ends for anyone who sues over the code (important in robotics and automotive, where patents are common) [T29]; Zephyr chose it for the same reason [T27]; it is the licence of Zephyr, NuttX, ROS 2, F´ and cFS, so code can move between them; it lets companies build products on it, which is how an OS family gets adopted. MIT is simpler but has no patent grant. GPL would protect the commons but would keep out exactly the industrial and automotive users the higher variants are for, and is incompatible with linking into many proprietary robot stacks. Third-party GPL parts stay at arm's length: the Linux kernel (GPLv2) is used unchanged and Core never goes into the kernel (Apache-2.0 is incompatible with GPLv2), ArduPilot (GPLv3) is reached only over MAVLink, as ArduPilot itself advises for closed code [T28], and seL4 (GPLv2 kernel) runs as a separate binary. PX4's BSD-3 licence raises no such issue [T36].

## 7. Why not a new kernel (and what the effort really is)

Writing our own microkernel would cost years before it ran a robot. seL4's design, implementation and proof took about 25 person-years for under 9,000 lines of C [T30]. Zephyr, starting from existing commercial code, took about three years and some 500 contributors to reach its first LTS release [T31]. Fuchsia took about five years from going public to its first consumer device, and Redox is still pre-stable after more than ten years [T32][T33]. A kernel brings no users until it has drivers, a network stack, tooling and trust, and every one of those already exists in the kernels we would be competing with. The value AIROX-R can add sits above the kernel: the bus, the broker, grounding, fault handling and fleet operations. If a kernel of our own ever makes sense, it would be a small, static, seL4-Microkit-style system for the Safe variant, built on seL4 rather than replacing it.

## 8. Roadmap

Estimates assume one developer working with AI assistance, roughly full-time, with a check at the end of every phase. Halve the speed for part-time work. Each phase ends with a check that must pass before the next starts.

| Phase | Build | Check (must pass) | Estimate |
| --- | --- | --- | --- |
| 0. Foundations | Repo, licence, governance files, CMake presets, Kconfig tree, CI (host + `native_sim` + QEMU), coding guideline (MISRA C++:2023 subset for Nano), message IDL and code generator | CI builds Core for host and Zephyr `native_sim`; a generated message round-trips through CDR | 2–3 weeks |
| 1. Core on two tiers (MVP part 1) | PAL for Linux and Zephyr; Core node API; Zenoh transport (zenoh-pico on Zephyr); permission broker and hash-chained action log; health and task watchdog | An ESP32-S3 node and a Linux node exchange typed messages; a stock ROS 2 Lyrical node on rmw_zenoh receives a topic published by the ESP32 with no bridge; a hazardous action without a valid token is refused and logged; a starved task trips the watchdog | 6–8 weeks |
| 2. A real robot (MVP part 2) | Edge image (Ubuntu 26.04 or Debian 13, PREEMPT_RT) on Pi 5; ESP32-S3 motor controller; ROS 2 interop through rmw_zenoh; MuJoCo/Gazebo simulation of the same robot; MCUboot OTA with rollback on the ESP32 | A ROS 2 teleop node drives the real and the simulated robot through Core; a bad firmware image rolls back by itself | 4–6 weeks |
| 3. AIRA-R lite | Port AIRA's orchestrator, grounding guard and broker integration to Edge; small Qwen model through llama.cpp; robot traps suite | "Drive to the charger" works by voice in sim and on the robot; zero actions on missing joints/sensors in the traps suite; every action read back | 4–6 weeks |
| **MVP release (v0.1)** | Nano + Edge + AIRA-R lite, documented, one reference robot | Demo video, install guide, CI green on hardware-in-the-loop rig | **about 4–6 months** |
| 4. Server and fleet | Fleet manager, update server with staged rollout (TUF metadata), Zenoh router, fleet action log, swarm task allocation | Two robots (one real, one simulated) updated in a staged rollout; one rollout halted automatically on failed health checks | 2–3 months |
| 5. Air | Companion-computer image, PX4 uXRCE-DDS and MAVLink integration, broker geofence | In PX4 SITL, an out-of-geofence request from the assistant is refused; a valid mission flies | 1–2 months |
| 6. Space (prototype) | Core as F´ components; RTEMS or Zephyr on a Cortex-M7 OBC dev board; FDIR tables, TMR store, scrubber, three-level watchdog, CCSDS space packets and framing, safe mode | Renode fault-injection campaign: injected bit flips corrected, stuck sensor isolated, hung task recovered, safe mode entered and exited by command | 4–6 months |
| 7. Safe (research) | seL4 Microkit PAL prototype; MISRA conformance report; requirements traceability | A control component isolated from a Linux VM running the assistant on seL4; crash of the VM does not stop control | open-ended; certification only with a funded partner |

What is deliberately **not** in the MVP: the Server tier, drones, space, safety certification, the ESP-IDF port, and any kernel work.

## 9. Risks

| Risk | Likelihood | Impact | Mitigation |
| --- | --- | --- | --- |
| Scope: five variants is a company's roadmap, not one person's | High | High | MVP is Nano + Edge only; other variants start only after v0.1 ships and has users |
| An LLM causes a physical accident | Medium | Severe | LLM never in a control loop; broker, envelope limits and read-back in code; hazardous actions need physical arming; e-stop is hardware, outside software |
| Zephyr's ESP32 support lags ESP-IDF (Wi-Fi/BLE features, power management) | Medium | Medium | Keep the PAL thin so an ESP-IDF port is cheap; pick boards with good Zephyr support for the reference robot |
| Core-on-zenoh-pico turns out not to interoperate cleanly with rmw_zenoh (key expressions, liveliness, type hashes change between ROS releases) | Medium | Medium | Prove it in Phase 1 before building on it; wrap the transport behind Core's bus interface; keep micro-ROS (XRCE-DDS) and a bridge as fallbacks |
| Liability and safety claims | Medium | High | Say clearly that the project is not certified; no safety claims without a certificate; follow ISO 10218 / IEC 61508 practices without claiming conformance |
| Space hardware and testing cost; radiation testing is expensive | High | Medium | Stay in simulation and fault injection; partner with a university CubeSat team for flight; reuse F´/cFS heritage instead of claiming our own |
| Export control (encryption, UAV and space software can fall under ITAR/EAR or national rules) | Low–medium | High | Publish only open-source, publicly available code; avoid controlled specifics (e.g. weapons payloads, certain crypto modules); get advice before working with defence users |
| EU Cyber Resilience Act obligations for products built on it | Medium | Medium | Security policy, SBOMs, signed releases and a vulnerability process from day one |
| Maintainer bandwidth (a one-person project to start with) | High | High | Fixed phase checks; one phase at a time; cut order: Safe, Space, Air, Server, then assistant features |
| Name and trademark clashes | Low | Low | Check the chosen name against existing projects and trademarks before creating the repo |

**Cut order if time runs short:** Safe research → Space → Air → Server → swarm and load controller on Edge. Never cut the permission broker, the action log, or read-back.

## 10. Decisions

Made on 6 December 2026:

1. **Go ahead** with Phase 0 (foundations).
2. **Name:** AIROX-R, with variants AIROX-R Nano, Edge, Server, Space and Air.
3. **Licence:** Apache-2.0.

Still open:

1. **Reference robot.** The roadmap assumes an ESP32-S3 motor controller plus a Raspberry Pi 5. A simulation-first start (MuJoCo or Gazebo) would move the hardware rig later.
2. **Transport.** Zenoh is recommended; Phase 1 must prove that Core on zenoh-pico interoperates with ROS 2 nodes on rmw_zenoh. micro-ROS (XRCE-DDS) is the fallback.

## 11. Sources

Checked on 6 December 2026. Where a fact rests on a vendor claim or a secondary source, the text says so.

### ROS 2, middleware, safety stacks, standards and simulation

docs.ros.org blocks automated fetches, so ROS facts were read from the documentation's own source files on GitHub.

- [M1] ros2/rclcpp (licence): <https://github.com/ros2/rclcpp>
- [M2] ROS 2 releases: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/Releases.rst>
- [M3] ROS 2 Lyrical Luth released: <https://discourse.openrobotics.org/t/ros-2-lyrical-luth-released/55021>
- [M4] Lyrical supported platforms: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/Releases/lyrical/supported-platforms.rst>
- [M5] About different middleware vendors: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/ROS-Framework/middleware/About-Different-Middleware-Vendors.rst>
- [M6] Working with Zenoh: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/Get-Started/Installation/RMW-Implementations/Non-DDS-Implementations/Working-with-Zenoh.rst>
- [M7] ROS 2 real-time programming: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/Capabilities/Motion-planning/Real-Time-Programming.rst>
- [M8] ros2_control controller manager: <https://control.ros.org/jazzy/doc/ros2_control/controller_manager/doc/userdoc.html>
- [M9] ROS 2 security: <https://raw.githubusercontent.com/ros2/ros2_documentation/rolling/source/Developer-Tools/Launch/Security/About-Security.rst>
- [M10] micro-ROS features: <https://micro.vulcanexus.org/docs/overview/features/>
- [M11] micro_ros_setup README: <https://raw.githubusercontent.com/micro-ROS/micro_ros_setup/rolling/README.md>
- [M12] micro-ROS ESP-IDF component: <https://raw.githubusercontent.com/micro-ROS/micro_ros_espidf_component/rolling/README.md>
- [M13] micro-ROS memory profiling: <https://micro.vulcanexus.org/docs/concepts/benchmarking/memo_prof/>
- [M14] Micro XRCE-DDS agent: <https://micro-xrce-dds.readthedocs.io/en/latest/agent.html>
- [M15] OMG DDS: <https://www.omg.org/spec/DDS/>
- [M16] OMG DDS-XRCE: <https://www.omg.org/spec/DDS-XRCE/>
- [M17] OMG DDS-Security: <https://www.omg.org/spec/DDS-SECURITY/>
- [M18] zenoh-pico README: <https://github.com/eclipse-zenoh/zenoh-pico>
- [M19] Zenoh-Pico footprint: <https://zenoh.io/blog/2022-06-09-zenoh-pico-above-and-beyond/>
- [M20] Zenoh-Pico on Raspberry Pi Pico: <https://zenoh.io/blog/2025-01-08-introducing-raspberry-pi-pico-support-in-zenoh-pico/>
- [M21] MAVLink: <https://mavlink.io/en/>
- [M22] iceoryx2: <https://github.com/eclipse-iceoryx/iceoryx2>
- [M23] Apex.OS: <https://www.apex.ai/apexos>
- [M24] AUTOSAR Classic Platform: <https://www.autosar.org/standards/classic-platform>
- [M25] AUTOSAR Adaptive Platform: <https://www.autosar.org/standards/adaptive-platform>
- [M26] Autoware: <https://github.com/autowarefoundation/autoware>
- [M27] eSOL eMCOS POSIX ASIL D: <https://esol.com/press/press_184.html>
- [M28] NVIDIA JetPack: <https://developer.nvidia.com/embedded/jetpack>
- [M29] Isaac ROS getting started: <https://nvidia-isaac-ros.github.io/getting_started/index.html>
- [M30] NVIDIA IGX Thor safety brief: <https://developer.download.nvidia.com/assets/igx/robotics-product-brief-igx-thor-safety-4473375.pdf>
- [M31] TÜV Rheinland and NVIDIA Halos for Robotics: <https://www.tuv.com/press/en/press-releases/tuv-rheinland-supports-nvidia-halos-for-robotics.html>
- [M32] Ubuntu real-time: <https://ubuntu.com/real-time>
- [M33] Space ROS: <https://space.ros.org/>
- [M34] PickNik, Space ROS: <https://picknik.ai/space-ros>
- [M35] ISO 10218-1:2025: <https://www.iso.org/standard/73934.html>
- [M36] ISO 13482: <https://www.iso.org/standard/53820.html>
- [M37] IEC 61508 standards development: <https://61508.org/knowledge/standards-development/>
- [M38] ISO 13849-1:2023 (Pilz): <https://www.pilz.com/en-DE/company/press/messages/articles/236647>
- [M39] IEC 62304 edition 2 changes: <https://criticalsoftware.com/en/newsroom/iec-62304-edition-2-changes>
- [M40] FAA AC 20-115D (DO-178C): <https://www.faa.gov/regulations_policies/advisory_circulars/index.cfm/go/document.information/documentNumber/20-115D>
- [M41] Gazebo releases: <https://gazebosim.org/docs/all/releases>
- [M42] MuJoCo: <https://github.com/google-deepmind/mujoco>
- [M43] Isaac Sim requirements: <https://docs.isaacsim.omniverse.nvidia.com/latest/installation/requirements.html>
- [M44] Antmicro, ESP32 platforms in Renode: <https://antmicro.com/blog/2026/11/xtensa-based-espressif-esp32-platforms-in-renode>
- [M45] Espressif QEMU: <https://github.com/espressif/esp-toolchain-docs/blob/main/qemu/README.md>
- [M46] Wokwi supported hardware: <https://docs.wokwi.com/getting-started/supported-hardware>
- [M47] PX4 simulation: <https://docs.px4.io/main/en/simulation/>
- [M48] ArduPilot SITL: <https://ardupilot.org/dev/docs/sitl-simulator-software-in-the-loop.html>

### Real-time kernels and Linux

- [R1] FreeRTOS home: <https://www.freertos.org/>
- [R2] AWS, FreeRTOS kernel fundamentals: <https://docs.aws.amazon.com/freertos/latest/userguide/dev-guide-freertos-kernel.html>
- [R3] FreeRTOS V11.0.0 with SMP: <https://FreeRTOS.org/2023/12/introducing-freertos-kernel-version-11-0-0-a-major-release-with-symmetric-multiprocessing-smp-support.html>
- [R4] SAFERTOS certification: <https://www.highintegritysystems.com/safertos/certification-and-standards/>
- [R5] micro-ROS FreeRTOS apps: <https://github.com/micro-ROS/freertos_apps>
- [R6] ESP-IDF FreeRTOS: <https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/freertos.html>
- [R7] ESP32 datasheet: <https://www.espressif.com/sites/default/files/documentation/esp32_datasheet_en.pdf>
- [R8] ESP32-S3: <https://www.espressif.com/en/products/socs/esp32-s3>
- [R9] ESP32-C6: <https://www.espressif.com/en/products/socs/esp32-c6>
- [R10] ESP32-P4: <https://www.espressif.com/en/products/socs/esp32-p4>
- [R11] Zephyr introduction: <https://docs.zephyrproject.org/latest/introduction/index.html>
- [R12] Zephyr, learn about: <https://www.zephyrproject.org/learn-about/>
- [R13] Zephyr safety overview: <https://docs.zephyrproject.org/latest/safety/safety_overview.html>
- [R14] micro-ROS as a Zephyr module: <https://zephyrproject.org/micro-ros-a-member-of-the-zephyr-project-and-integrated-into-the-zephyr-build-system-as-a-module/>
- [R15] Apache NuttX: <https://nuttx.apache.org/>
- [R16] NuttX, about: <https://nuttx.apache.org/docs/latest/introduction/about.html>
- [R17] PX4 architecture (NuttX): <https://docs.px4.io/main/en/concept/architecture>
- [R18] ChibiOS: <http://www.chibios.org/dokuwiki>
- [R19] ChibiOS/RT (Wikipedia): <https://en.wikipedia.org/wiki/ChibiOS/RT>
- [R20] ArduPilot porting (ChibiOS): <https://ardupilot.org/dev/docs/porting.html>
- [R21] RTEMS: <https://www.rtems.org/>
- [R22] RTEMS licence requirements: <https://docs.rtems.org/docs/6.2/eng/license-requirements.html>
- [R23] ESA RTEMS SMP qualification data package: <https://rtems-qual.io.esa.int/>
- [R24] Wind River VxWorks: <https://www.windriver.com/products/vxworks>
- [R25] VxWorks 7 languages: <https://www.windriver.com/resource/vxWorks-7-where-real-time-meets-the-intelligent-edge>
- [R26] Wind River safety standards: <https://www.windriver.com/solutions/standards>
- [R27] VxWorks (Wikipedia): <https://en.wikipedia.org/wiki/VxWorks>
- [R28] VxWorks ROS 2 build kit: <https://github.com/Wind-River/vxworks7-ros2-build>
- [R29] QNX: <https://qnx.software/>
- [R30] QNX OS for Safety: <https://qnx.software/en/software/products-and-solutions/qnx-os-and-os-for-safety>
- [R31] QNX Everywhere target images: <https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti/intro.html>
- [R32] QNX for robotics: <https://qnx.software/en/industries/robotics>
- [R33] Linux 6.12 real-time: <https://phoronix.com/news/Linux-6.12-Does-Real-Time>
- [R34] Linux 7.1 32-bit ARM RT: <https://phoronix.com/news/linux-7.1-arm-rt>
- [R35] ROS 2 real-time latency study: <https://arxiv.org/pdf/2307.04148>
- [R36] Ubuntu real-time, measuring latency: <https://documentation.ubuntu.com/real-time/latest/how-to/measure-maximum-latency>
- [R37] Yocto 6.0 release notes: <https://docs.yoctoproject.org/6.0/migration-guides/release-notes-6.0.html>
- [R38] meta-ros: <https://github.com/ros/meta-ros>
- [R39] Buildroot LTS: <https://buildroot.org/lts.html>
- [R40] Ubuntu Core: <https://ubuntu.com/core>
- [R41] Ubuntu Core for robotics: <https://ubuntu.com/robotics/docs/explanations/ubuntu-core/>

### Flight and space software

- [S1] NASA cFS bundle: <https://github.com/nasa/cFS>
- [S2] NASA Goddard, core Flight System: <https://etd.gsfc.nasa.gov/capabilities/core-flight-system/>
- [S3] cFE application developer's guide: <https://github.com/nasa/cFE/blob/main/docs/cFE%20Application%20Developers%20Guide.md>
- [S4] cFS releases: <https://github.com/nasa/cFS/releases>
- [S5] cFS Health & Safety app: <https://github.com/nasa/HS>
- [S6] cFS Limit Checker app: <https://github.com/nasa/LC>
- [S7] cFS app catalogue: <https://etd.gsfc.nasa.gov/capabilities/core-flight-system/catalog>
- [S8] F Prime: <https://github.com/nasa/fprime>
- [S9] F Prime code style (v3.1.0): <https://nasa.github.io/fprime/v3.1.0/UsersGuide/dev/code-style.html>
- [S10] F Prime releases: <https://github.com/nasa/fprime/releases>
- [S11] F Prime CCSDS protocols: <https://fprime.jpl.nasa.gov/devel/docs/reference/system-functional/ccsds-protocol/>
- [S12] JPL, the software powering Ingenuity: <https://www.jpl.nasa.gov/news/meet-the-open-source-software-powering-nasas-ingenuity-mars-helicopter/>
- [S13] Ingenuity on Linux: <https://thenewstack.io/how-the-first-helicopter-on-mars-uses-off-the-shelf-hardware-and-linux/>
- [S14] F Prime supported platforms: <https://fprime.jpl.nasa.gov/devel/docs/user-manual/framework/supported-platforms/>
- [S15] PX4 Autopilot: <https://github.com/PX4/PX4-Autopilot>
- [S16] PX4 architecture: <https://docs.px4.io/main/en/concept/architecture.html>
- [S17] PX4 uXRCE-DDS: <https://docs.px4.io/main/en/middleware/uxrce_dds.html>
- [S18] PX4 safety and failsafes: <https://docs.px4.io/main/en/config/safety.html>
- [S19] Pixhawk series: <https://docs.px4.io/main/en/flight_controller/pixhawk_series>
- [S20] ArduPilot: <https://github.com/ArduPilot/ardupilot>
- [S21] Learning ArduPilot: <https://ardupilot.org/dev/docs/learning-ardupilot-introduction.html>
- [S22] ArduPilot ROS 2: <https://ardupilot.org/dev/docs/ros2-install.html>
- [S23] ArduPilot Copter failsafes: <https://ardupilot.org/copter/docs/failsafe-landing-page.html>
- [S24] seL4, about: <https://sel4.systems/About/>
- [S25] seL4 CACM paper (2010): <https://cacmb4.acm.org/magazines/2010/6/92498-sel4-formal-verification-of-an-operating-system-kernel>
- [S26] seL4 verified configurations: <https://docs.sel4.systems/projects/sel4/verified-configurations.html>
- [S27] seL4 MCS tutorial: <https://docs.sel4.systems/Tutorials/mcs.html>
- [S28] seL4 news: <https://sel4.systems/news/>
- [S29] seL4 licence: <https://github.com/seL4/seL4/blob/master/LICENSE.md>
- [S30] seL4 Microkit: <https://trustworthy.systems/projects/microkit>
- [S31] LionsOS: <https://trustworthy.systems/projects/LionsOS/>
- [S32] seL4 uses: <https://sel4.systems/use.html>
- [S33] libcsp: <https://github.com/libcsp/libcsp>
- [S34] KubOS docs mirror: <https://kubos-preservation-group.github.io/kubos>
- [S35] First Raspberry Pi CubeSat: <https://www.raspberrypi.com/news/worlds-first-raspberry-pi-powered-cubesat-celebrates-record-making-orbit/>
- [S36] GASPACS (Wikipedia): <https://en.wikipedia.org/wiki/GASPACS>
- [S37] NASA, radiation effects and COTS parts in SmallSats: <https://s3vi.ndc.nasa.gov/ssri-kb/static/resources/Radiation%20Effects%20and%20COTS%20Parts%20in%20SmallSats.pdf>
- [S38] NASA SmallSat state of the art, avionics: <https://www.nasa.gov/smallsat-institute/sst-soa/small-spacecraft-avionics/>
- [S39] Gaisler GR712RC: <https://gaisler.com/gr712rc>
- [S40] Gaisler GR740 product brief: <https://download.gaisler.com/products/gr740/doc/Product%20Brief_GR740_20241209.pdf>
- [S41] Microchip rad-tolerant Arm MCUs (SAMV71Q21RT): <https://www.microchip.com/en-us/about/news-releases/products/cots-to-radiation-tolerant-and-radiation-hardened-arm-core-mcus>
- [S42] Microchip RT PolarFire SoC: <https://www.microchip.com/en-us/about/news-releases/products/radiation-tolerant-polarfire-soc-fpgas-offer-low-power-zero-configuration>
- [S43] NASA fault management handbook (draft): <https://nasa.gov/wp-content/uploads/2015/04/636372main_NASA-HDBK-1002_Draft.pdf>
- [S44] ESA SEFUW, Zynq scrubbing and TMR: <https://indico.esa.int/event/130/contributions/707/attachments/796/973/ESA_SEFUW_Zynq_March_2016_B.pdf>
- [S45] NASA SpaceCube and COTS: <https://nepp.nasa.gov/workshops/etw2020/talks/18-JUN-THU/1030-Petrick-NEPP-ETW-20205002774-SpaceCube-COTS.pdf>
- [S46] Gaisler GR-SBC-GR740: <https://www.gaisler.com/products/gr-sbc-gr740>
- [S47] ECSS-E-ST-40C Rev.1: <https://ecss.nl/standard/ecss-e-st-40c-rev-1-software-30-april-2025>
- [S48] ECSS-E-ST-70-41C (PUS): <https://ecss.nl/wp-content/uploads/2016/06/ECSS-E-ST-70-41C15April2016.pdf>
- [S49] NASA software classification (NPR 7150.2D): <https://swehb.nasa.gov/spaces/SWEHBVC/pages/50888877/SWE-020+-+Software+Classification>
- [S50] CCSDS 133.0-B-2 Space Packet Protocol: <https://public.ccsds.org/Pubs/133x0b2e2.pdf>
- [S51] CCSDS 132.0-B-3 TM Space Data Link: <https://public.ccsds.org/Pubs/132x0b3.pdf>
- [S52] CCSDS 232.0-B-4 TC Space Data Link: <https://public.ccsds.org/Pubs/232x0b4e1c1.pdf>
- [S53] CCSDS 732.0-B-5 AOS Space Data Link: <https://ccsds.org/wp-content/uploads/gravity_forms/5-448e85c647331d9cbaf66c096458bdd5/2025/10/732x0b5ec1.pdf>
- [S54] CCSDS 732.1-B-3 USLP: <https://public.ccsds.org/Pubs/732x1b3e1.pdf>
- [S55] CCSDS 355.0-B-2 SDLS: <https://ccsds.org/Pubs/355x0b2.pdf>
- [S56] CCSDS 727.0-B-5 CFDP: <https://public.ccsds.org/Pubs/727x0b5.pdf>
- [S57] Proximity-1 (ISO 22663:2015): <https://www.iso.org/standard/67091.html>

### C++, Rust, security, build, licensing, AI and effort

- [T1] cppreference, freestanding implementations: <https://en.cppreference.com/w/cpp/freestanding>
- [T2] MISRA C++:2023: <https://misra.org.uk/product/misra-cpp2023/>
- [T3] AUTOSAR C++14 guidelines: <https://www.autosar.org/fileadmin/standards/R17-03_R1.1.0/AP/AUTOSAR_RS_CPP14Guidelines.pdf>
- [T4] Embedded Template Library: <https://github.com/ETLCPP/etl>
- [T5] Zephyr C++ support: <https://docs.zephyrproject.org/latest/develop/languages/cpp/index.html>
- [T6] ESP-IDF C++ support: <https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32c6/api-guides/cplusplus.html>
- [T7] GCC 16.1 release: <https://gcc.gnu.org/pipermail/gcc-announce/2026/000190.html>
- [T8] Herb Sutter, reflection voted into C++26: <https://herbsutter.com/2025/06/>
- [T9] Ferrocene qualification (December 2025): <https://www.businesswire.com/news/home/20251203818102/en>
- [T10] Espressif, esp-hal 1.0: <https://developer.espressif.com/blog/2025/10/esp-hal-1/>
- [T11] Google, Rust in Android: <https://blog.google/security/rust-in-android-move-fast-fix-things/>
- [T12] MCUboot on Zephyr: <https://docs.mcuboot.com/readme-zephyr>
- [T13] ESP32 Secure Boot v2: <https://docs.espressif.com/projects/esp-idf/en/v5.0.4/esp32/security/secure-boot-v2.html>
- [T14] U-Boot FIT signature verification: <https://docs.u-boot.org/en/latest/usage/fit/signature.html>
- [T15] FOSDEM 2025, open-source A/B update solutions: <https://fosdem.org/2025/events/attachments/fosdem-2025-6299-exploring-open-source-dual-a-b-update-solutions-for-embedded-linux/slides/236750/leon-anav_nHAgFc8.pdf>
- [T16] meta-rauc: <https://github.com/rauc/meta-rauc>
- [T17] Uptane standard: <https://uptane.org/docs/1.0.0/standard/uptane-standard>
- [T18] CRA reporting regime is live: <https://www.traverssmith.com/knowledge/knowledge-container/the-eu-cyber-resilience-acts-vulnerability-and-incident-reporting-requirements-are-now-live/>
- [T19] European Commission, CRA and open source: <https://digital-strategy.ec.europa.eu/en/policies/cra-open-source>
- [T20] Arm, Qwen3-0.6B on Raspberry Pi 5: <https://developer.arm.com/ai/models/hugging-face/Arm/qwen3-0-6b-base-q4-k-m-llamacpp-raspberrypi5/qwen3-0.6b-base-q4_k_m-gguf>
- [T21] LLM performance on Raspberry Pi 5 (Slips docs): <https://stratospherelinuxips.readthedocs.io/en/develop/immune/research_rpi_llm_performance.html>
- [T22] NVIDIA JetPack 6.2 Super mode benchmarks: <https://developer.nvidia.com/blog/nvidia-jetpack-6-2-brings-super-mode-to-nvidia-jetson-orin-nano-and-jetson-orin-nx-modules>
- [T23] Qwen3.5-0.8B model card: <https://huggingface.co/Qwen/Qwen3.5-0.8B>
- [T24] llama.cpp grammars and JSON schema: <https://github.com/ggml-org/llama.cpp/blob/master/grammars/README.md>
- [T25] Zephyr Kconfig: <https://docs.zephyrproject.org/latest/build/kconfig/index.html>
- [T26] CMake presets: <https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html>
- [T27] Zephyr FAQ (licence): <https://zephyrproject.org/faqs/>
- [T28] ArduPilot and GPLv3: <https://ardupilot.org/dev/docs/license-gplv3.html>
- [T29] Apache License 2.0: <https://www.apache.org/licenses/LICENSE-2.0>
- [T30] seL4 verification effort in numbers: <https://trustworthy.systems/projects/OLD/l4.verified/numbers>
- [T31] Zephyr 1.14 LTS announcement: <https://zephyrproject.org/the-zephyr-project-announces-major-technical-milestone-with-new-long-term-support-code-release/>
- [T32] Fuchsia (Wikipedia): <https://en.wikipedia.org/wiki/Fuchsia_(operating_system)>
- [T33] Redox OS (Wikipedia): <https://en.wikipedia.org/wiki/RedoxOS>
- [T34] Raspberry Pi AI HAT+ 2 review (Jeff Geerling): <https://jeffgeerling.com/blog/2026/raspberry-pi-ai-hat-2>
- [T35] ESP-DL: <https://docs.espressif.com/projects/esp-dl/en/latest/>
- [T36] PX4 licence: <https://docs.px4.io/main/en/contribute/licenses>
