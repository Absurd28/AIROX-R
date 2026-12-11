#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the ESP8266 firmware and the site's LittleFS image.
#   ports/esp8266/scripts/build.sh
# Needs (in WSL): arduino-cli with the esp8266:esp8266@3.1.2 core, set up as in
# ports/esp8266/README.md. Output: $WORK/out/{airoxr_web.bin,fs.bin}.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
WORK="${AIROXR_ESP8266_WORK:-$HOME/.cache/airoxr-esp8266}"
CLI="$WORK/arduino/bin/arduino-cli --config-file $WORK/arduino/cli.yaml"
CORE="$WORK/arduino/data/packages/esp8266"
MKLITTLEFS="$(ls "$CORE"/tools/mklittlefs/*/mklittlefs | head -1)"
FQBN="esp8266:esp8266:nodemcuv2:eesz=4M2M,xtal=160"  # 160 MHz: TLS handshakes take half as long
FS_SIZE=$((0x3FA000 - 0x200000))  # 4M2M layout: file system at 0x200000..0x3FA000

COPY="$WORK/port-src"
OUT="$WORK/out"
rm -rf "$COPY" "$OUT"
mkdir -p "$COPY" "$OUT/data/site"
tar -C "$REPO" -cf - ports/esp8266/lib ports/esp8266/firmware ports/esp8266/site | tar -C "$COPY" -xf -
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

# ---- firmware ---------------------------------------------------------------
LOG="$OUT/compile.log"
if ! $CLI compile --fqbn "$FQBN" --warnings default \
    --build-property "compiler.cpp.extra_flags=-I$PORT/lib -DAIROXR_WEB" \
    --output-dir "$OUT/fw" "$PORT/firmware/airoxr_web" >"$LOG" 2>&1; then
    grep -E 'error' -A4 "$LOG" | head -60
    echo "build failed; full log: $LOG" >&2
    exit 1
fi
grep -E '^(Sketch uses|Global variables|\. Variables|ICACHE|IROM|IRAM|DATA|RODATA|BSS)' "$LOG" || tail -n 12 "$LOG"
cp "$OUT/fw/airoxr_web.ino.bin" "$OUT/airoxr_web.bin"
sha256sum "$OUT/airoxr_web.bin" "$OUT/fs.bin"
