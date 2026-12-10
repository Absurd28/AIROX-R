#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Download the Zenoh router, zenohd 1.10.2 (x86_64 Linux standalone release),
# check it against a pinned SHA-256, and unpack it to ~/.cache/airoxr-zenohd.
# Tests that need a router (test_zenoh, tests/integration) look for it there.
set -euo pipefail

VERSION=1.10.2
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
