#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# An arm64 (aarch64) Linux cross-compiler for the Edge build (preset
# edge-arm64), without root.
#
#   scripts/get-aarch64-toolchain.sh
#
# If aarch64-linux-gnu-g++ is on PATH (CI installs Ubuntu's with apt), that
# one is used and nothing is downloaded. Otherwise Debian 13's cross-compiler
# packages (g++-aarch64-linux-gnu and what it needs that the host lacks) are
# fetched with apt-get download, checked by apt against the archive's signed
# indexes, and unpacked into ~/.cache/airoxr-aarch64 with dpkg-deb -x. Nothing
# is installed system-wide. Needs a Debian 13 host with apt (no root).
# Prints the toolchain root; cmake/toolchains/aarch64-linux-gnu.cmake reads it
# from AIROXR_AARCH64_ROOT (empty means: use PATH).
set -euo pipefail

ROOT="${AIROXR_AARCH64_ROOT:-$HOME/.cache/airoxr-aarch64}"

if command -v aarch64-linux-gnu-g++ >/dev/null 2>&1; then
    echo "get-aarch64-toolchain: using $(command -v aarch64-linux-gnu-g++)"
    exit 0
fi
if [ -x "$ROOT/usr/bin/aarch64-linux-gnu-g++" ]; then
    echo "get-aarch64-toolchain: already in $ROOT"
    exit 0
fi

# The packages apt would install: the cross-compiler and the arm64 libraries
# it builds against. Host libraries it needs (libisl, libmpc, ...) come with
# the host's own gcc.
mapfile -t PKGS < <(apt-get install -s -qq g++-aarch64-linux-gnu 2>/dev/null | awk '/^Inst /{print $2}')
if [ "${#PKGS[@]}" -eq 0 ]; then
    echo "get-aarch64-toolchain: apt found nothing to fetch (is this Debian 13 with apt?)" >&2
    exit 1
fi
DL="$(mktemp -d)"
trap 'rm -rf "$DL"' EXIT
(cd "$DL" && apt-get download -qq "${PKGS[@]}")
mkdir -p "$ROOT"
for deb in "$DL"/*.deb; do
    dpkg-deb -x "$deb" "$ROOT"
done
# binutils loads private libraries (libbfd-*-arm64.so) from the host's
# /usr/lib/x86_64-linux-gnu, where they are not. Each binutils program becomes
# a wrapper that adds the unpacked copy to LD_LIBRARY_PATH, with the real
# program moved to usr/libexec/airoxr-binutils.
mkdir -p "$ROOT/usr/libexec/airoxr-binutils"
for f in "$ROOT"/usr/bin/aarch64-linux-gnu-*; do
    [ -L "$f" ] && continue
    readelf -d "$f" 2>/dev/null | grep -q -- '-arm64\.so' || continue
    name="$(basename "$f")"
    mv "$f" "$ROOT/usr/libexec/airoxr-binutils/$name"
    cat > "$f" <<WRAP
#!/bin/sh
root="\$(cd "\$(dirname "\$(readlink -f "\$0")")/../.." && pwd)"
LD_LIBRARY_PATH="\$root/usr/lib/x86_64-linux-gnu\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}" \\
    exec "\$root/usr/libexec/airoxr-binutils/$name" "\$@"
WRAP
    chmod +x "$f"
done
# The packages name the compilers with their version (aarch64-linux-gnu-g++-14);
# the unversioned names are relative symlinks, which survive unpacking.
"$ROOT/usr/bin/aarch64-linux-gnu-g++" --version | head -1
echo "get-aarch64-toolchain: ${#PKGS[@]} packages in $ROOT"
