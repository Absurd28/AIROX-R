#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Download the Zenoh router, zenohd 1.10.2 (x86_64 Linux standalone release),
# check it against a pinned SHA-256, and unpack it to ~/.cache/airoxr-zenohd.
# Tests that need a router (test_zenoh, tests/integration) look for it there.
#
#   scripts/get-zenohd.sh [--serial]
#
# --serial instead builds zenohd 1.10.2 from source with the serial link
# (zenoh's transport_serial feature, not in the release binaries), for the
# ESP32-S3 in QEMU, whose only link is a UART. It needs cargo (rustup); the
# source pins its own Rust toolchain. The binary goes to
# ~/.cache/airoxr-zenohd-serial; the build tree is removed afterwards.
set -euo pipefail

VERSION=1.10.2

if [ "${1:-}" = "--serial" ]; then
    # SHA-256 of GitHub's source archive for the tag, recorded on 11 Dec 2026.
    SRC_SHA256=45515fb64f6aaa0080521d2ea31362f13fc81302ce4f490659c5c3af84e45bd5
    SRC_URL="https://github.com/eclipse-zenoh/zenoh/archive/refs/tags/$VERSION.tar.gz"
    SDIR="${AIROXR_ZENOHD_SERIAL_DIR:-$HOME/.cache/airoxr-zenohd-serial}"
    if [ -x "$SDIR/zenohd" ] && "$SDIR/zenohd" --version 2>/dev/null | grep -q "v$VERSION"; then
        echo "get-zenohd: zenohd $VERSION (serial) already in $SDIR"
        exit 0
    fi
    rm -rf "$SDIR/src" && mkdir -p "$SDIR/src"
    curl -sSLf -o "$SDIR/zenoh-src.tar.gz" "$SRC_URL"
    echo "$SRC_SHA256  $SDIR/zenoh-src.tar.gz" | sha256sum -c --quiet -
    tar -xzf "$SDIR/zenoh-src.tar.gz" -C "$SDIR/src" --strip-components=1
    rm -f "$SDIR/zenoh-src.tar.gz"
    (cd "$SDIR/src" && cargo build --release --locked -p zenohd --features zenoh/transport_serial)
    cp "$SDIR/src/target/release/zenohd" "$SDIR/zenohd"
    rm -rf "$SDIR/src"
    echo "get-zenohd: zenohd $VERSION (serial) in $SDIR"
    exit 0
fi

SHA256=319a29fe9a5883103d2f96acc31643435a9453e95d2350f5f2572c56d85092a5
URL="https://github.com/eclipse-zenoh/zenoh/releases/download/$VERSION/zenoh-$VERSION-x86_64-unknown-linux-gnu-standalone.zip"
DIR="${AIROXR_ZENOHD_DIR:-$HOME/.cache/airoxr-zenohd}"

if [ -x "$DIR/zenohd" ] && "$DIR/zenohd" --version 2>/dev/null | grep -q "v$VERSION"; then
    echo "get-zenohd: zenohd $VERSION already in $DIR"
    exit 0
fi
mkdir -p "$DIR"
curl -sSLf -o "$DIR/zenoh.zip" "$URL"
echo "$SHA256  $DIR/zenoh.zip" | sha256sum -c --quiet -
python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extract("zenohd", sys.argv[2])' "$DIR/zenoh.zip" "$DIR"
chmod +x "$DIR/zenohd"
rm -f "$DIR/zenoh.zip"
echo "get-zenohd: zenohd $VERSION in $DIR"
