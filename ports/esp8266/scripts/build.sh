#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the ESP8266 firmware and the site's LittleFS image.
#   ports/esp8266/scripts/build.sh          the web build: LAN site and the public relay
#   ports/esp8266/scripts/build.sh --bus    the bus build: LAN site and the AIROX-R bus
# The ESP8266 has not the RAM for the relay and the bus together (decision
# 0006), so they are two builds of one source.
# Needs (in WSL): arduino-cli with the esp8266:esp8266@3.1.2 core, set up as in
# ports/esp8266/README.md; for --bus also CMake, a host C/C++ compiler and
# python with requirements-dev.txt (AIROXR_PYTHON) for Core's generated files.
# Output: $WORK/out/{airoxr_web.bin,fs.bin}, or $WORK/out-bus/airoxr_web_bus.bin.
set -euo pipefail

BUS=0
if [ "${1:-}" = "--bus" ]; then
    BUS=1
fi

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
WORK="${AIROXR_ESP8266_WORK:-$HOME/.cache/airoxr-esp8266}"
CLI="$WORK/arduino/bin/arduino-cli --config-file $WORK/arduino/cli.yaml"
CORE="$WORK/arduino/data/packages/esp8266"
MKLITTLEFS="$(ls "$CORE"/tools/mklittlefs/*/mklittlefs | head -1)"
FQBN="esp8266:esp8266:nodemcuv2:eesz=4M2M,xtal=160"  # 160 MHz: TLS handshakes take half as long
FS_SIZE=$((0x3FA000 - 0x200000))  # 4M2M layout: file system at 0x200000..0x3FA000

COPY="$WORK/port-src"
OUT="$WORK/out"
BIN=airoxr_web
if [ "$BUS" = 1 ]; then
    COPY="$WORK/port-src-bus"
    OUT="$WORK/out-bus"
    BIN=airoxr_web_bus
fi
rm -rf "$COPY" "$OUT"
mkdir -p "$COPY" "$OUT/data/site"
tar -C "$REPO" -cf - ports/esp8266/lib ports/esp8266/firmware ports/esp8266/site \
    ports/esp8266/zenoh_port | tar -C "$COPY" -xf -
PORT="$COPY/ports/esp8266"

# ---- site -> LittleFS image -------------------------------------------------
# Text files get a gzip twin (-n: no timestamp, so the image is reproducible).
cp -r "$PORT/site/." "$OUT/data/site/"
find "$OUT/data/site" -type f \( -name '*.html' -o -name '*.css' -o -name '*.js' -o -name '*.svg' \
    -o -name '*.json' -o -name '*.txt' -o -name '*.xml' \) -exec gzip -9 -n -k {} \;
# Site version: CRC-32 over every file name and its bytes, in sorted order.
python3 - "$OUT/data/site" <<'EOF'
import pathlib, sys, zlib
root = pathlib.Path(sys.argv[1])
crc = 0
for p in sorted(root.rglob("*")):
    if p.is_file():
        crc = zlib.crc32(p.relative_to(root).as_posix().encode() + b"\0" + p.read_bytes(), crc)
(root / ".version").write_text(f"{crc:08x}\n")
print(f"site: version {crc:08x}")
EOF
# Root certificates for the relay's TLS: Mozilla's list as packaged by Debian
# (ca-certificates), one DER file per root in an ar archive, which is what the
# core's BearSSL CertStore reads (/certs.ar; it writes /certs.idx itself).
CA_BUNDLE="${AIROXR_CA_BUNDLE:-/etc/ssl/certs/ca-certificates.crt}"
python3 - "$CA_BUNDLE" "$OUT/data/certs.ar" <<'EOF'
import base64, re, sys
pems = re.findall(rb"-----BEGIN CERTIFICATE-----(.+?)-----END CERTIFICATE-----",
                  open(sys.argv[1], "rb").read(), re.S)
with open(sys.argv[2], "wb") as ar:
    ar.write(b"!<arch>\n")
    for i, pem in enumerate(pems):
        der = base64.b64decode(b"".join(pem.split()))
        name = f"ca_{i:03d}.der/".encode()
        ar.write(name.ljust(16) + b"0".ljust(12) + b"0".ljust(6) + b"0".ljust(6) +
                 b"644".ljust(8) + str(len(der)).encode().ljust(10) + b"`\n")
        ar.write(der + (b"\n" if len(der) % 2 else b""))
print(f"certs: {len(pems)} root certificates from {sys.argv[1]}")
EOF
"$MKLITTLEFS" -c "$OUT/data" -p 256 -b 8192 -s "$FS_SIZE" "$OUT/fs.bin" >/dev/null
echo "site: $(du -sb "$OUT/data/site" | cut -f1) bytes in $(find "$OUT/data/site" -type f | wc -l) files -> fs.bin"

# ---- libraries (bus build): zenoh-pico and AIROX-R Core -----------------------
LIBS="$WORK/libraries"
if [ "$BUS" = 1 ]; then
# A CMake configure of the repo with configs/esp8266_defconfig does the work
# the host build does: Kconfig -> airoxr/config.h, msggen -> message headers,
# and zenoh-pico 1.10.2 (pinned by SHA-256) with its generated config.h for
# the cooperative build (no threads, TCP only, 1024-byte buffers). Those files
# become two Arduino libraries; arduino-cli compiles everything under src/.
CFG="$WORK/cfg"
PY="${AIROXR_PYTHON:-python3}"
cmake -S "$REPO" -B "$CFG" -DAIROXR_DEFCONFIG="$REPO/configs/esp8266_defconfig" \
    -DAIROXR_BUILD_TESTS=OFF -DPython3_EXECUTABLE="$(command -v "$PY")" >"$OUT/cmake.log" 2>&1 || {
    tail -30 "$OUT/cmake.log"; exit 1; }
cmake --build "$CFG" --target airoxr_core_msgs >>"$OUT/cmake.log" 2>&1 || {
    tail -30 "$OUT/cmake.log"; exit 1; }
ZP_SRC="$CFG/_deps/zenohpico-src"
rm -rf "$LIBS"
mkdir -p "$LIBS/zenohpico/src" "$LIBS/airoxr/src"

# zenoh-pico: its sources and headers, without the other platforms' code, and
# our platform (ports/esp8266/zenoh_port) through ZP_SYSTEM_PLATFORM_HEADER.
ZL="$LIBS/zenohpico"
cp -r "$ZP_SRC/include/." "$ZL/src/"
cp -r "$ZP_SRC/src/." "$ZL/src/zenoh-pico-src/"
for d in arduino emscripten espidf flipper freertos mbed rpi_pico socket threadx unix windows zephyr; do
    rm -rf "$ZL/src/zenoh-pico-src/system/$d"
done
find "$ZL/src/zenoh-pico-src/link/transport" -name '*_*.c*' ! -name 'address.c' \
    \( -path '*/tcp/*' -o -path '*/udp/*' -o -path '*/serial/*' -o -path '*/bt/*' \) -delete
cp "$PORT/zenoh_port/"*.cpp "$PORT/zenoh_port/"*.h "$ZL/src/"
cp "$CFG/_deps/zenohpico-build/include/zenoh-pico/config.h" "$ZL/src/zenoh-pico/config.h"
sed -i 's|^#define INCLUDE_ZENOH_PICO_CONFIG_H$|&\n#define ZP_SYSTEM_PLATFORM_HEADER "zenoh_esp8266_platform.h"|' \
    "$ZL/src/zenoh-pico/config.h"
grep -q ZP_SYSTEM_PLATFORM_HEADER "$ZL/src/zenoh-pico/config.h"
cp "$ZP_SRC/LICENSE" "$ZL/"
printf '%s\n' "name=zenohpico" "version=1.10.2" "author=ZettaScale Technology" \
    "maintainer=AIROX-R (generated by ports/esp8266/scripts/build.sh)" \
    "sentence=zenoh-pico 1.10.2 with the AIROX-R ESP8266 platform" "paragraph=" \
    "category=Communication" "url=https://github.com/eclipse-zenoh/zenoh-pico" \
    "architectures=esp8266" >"$ZL/library.properties"

# AIROX-R Core (cooperative PAL), its generated headers, Monocypher, and the
# portable apps the firmware runs (apps/nano_node, apps/common).
AL="$LIBS/airoxr/src"
cp -r "$REPO/core/include/airoxr" "$AL/"
cp -r "$CFG/generated/include/." "$AL/"
cp -r "$CFG/generated/msgs/." "$AL/"
for f in action action_log broker cdr crypto hal node ros2_keys token transport variant \
    watchdog zenoh_transport; do
    cp "$REPO/core/src/$f.cpp" "$AL/"
done
cp "$REPO/core/src/coop/pal.cpp" "$AL/coop_pal.cpp"
cp "$REPO/third_party/monocypher/"monocypher*.[ch] "$AL/"
cp "$REPO/apps/nano_node/src/"nano_node.* "$REPO/apps/common/"arming.* "$AL/"
# arduino-cli finds a library by a header at the root of its src/: the
# firmware includes this one before any airoxr/... header.
echo "// Generated: marks the AIROX-R Core library for arduino-cli." >"$AL/airoxr_core.h"
printf '%s\n' "name=airoxr" "version=0.2.0" "author=AIROX-R" \
    "maintainer=AIROX-R (generated by ports/esp8266/scripts/build.sh)" \
    "sentence=AIROX-R Core for Nano Lite (cooperative PAL, Zenoh)" "paragraph=" \
    "category=Communication" "url=https://github.com/Absurd28/AIROX-R" \
    "architectures=esp8266" "depends=zenohpico" >"$LIBS/airoxr/library.properties"
echo "libraries: zenoh-pico $(find "$ZL/src" -name '*.c' -o -name '*.cpp' | wc -l) files," \
    "Core $(ls "$AL"/*.c* | wc -l) files -> $LIBS"
fi

# ---- firmware ---------------------------------------------------------------
LOG="$OUT/compile.log"
EXTRA="-I$PORT/lib -DAIROXR_WEB"
LIBARGS=()
CEXTRA=""
if [ "$BUS" = 1 ]; then
    # zenoh-pico's declare-and-send path is deeper than the core's 4 KB loop
    # stack, which by default sits in the system stack area: an overflow there
    # corrupts the SDK's frames (Exception 2 in sys context). The bus build
    # takes a 6 KB loop stack in RAM instead (setup() opts out of "extra 4k");
    # the board's peak was 4.6 KB, reported by the shell's `bus` command.
    STACK=6144
    EXTRA="$EXTRA -DAIROXR_NANO_BUS -DCONT_STACKSIZE=$STACK"
    CEXTRA="-DCONT_STACKSIZE=$STACK"
    LIBARGS=(--libraries "$LIBS")
    # arduino-cli's precompiled-core cache key ignores extra flags, so the bus
    # build keeps its own cache, one per stack size: otherwise it would reuse
    # a core built with another loop stack (the web build's is 4 KB).
    export ARDUINO_BUILD_CACHE_PATH="$WORK/build-cache-bus-$STACK"
fi
if ! $CLI compile --fqbn "$FQBN" --warnings default "${LIBARGS[@]}" \
    --build-property "compiler.cpp.extra_flags=$EXTRA" \
    --build-property "compiler.c.extra_flags=$CEXTRA" \
    --output-dir "$OUT/fw" "$PORT/firmware/airoxr_web" >"$LOG" 2>&1; then
    grep -E 'error' -A4 "$LOG" | head -60
    echo "build failed; full log: $LOG" >&2
    exit 1
fi
grep -E '^(Sketch uses|Global variables|\. Variables|ICACHE|IROM|IRAM|DATA|RODATA|BSS)' "$LOG" || tail -n 12 "$LOG"
cp "$OUT/fw/airoxr_web.ino.bin" "$OUT/$BIN.bin"
sha256sum "$OUT/$BIN.bin" "$OUT/fs.bin"
