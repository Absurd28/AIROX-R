#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build a base_controller image for the Linux rover's update agent
# (apps/update_agent): an Edge build with this version, Release, stripped.
#
#   scripts/build-linux-image.sh VERSION OUT [--selftest-fail]
#
# --selftest-fail builds a deliberately bad image whose self-test fails
# (CONFIG_AIROXR_UPDATE_SELFTEST_FAIL), for the checks. The build directory is
# build/linux-image (reused; each version reconfigures it). zenoh-pico comes
# from build/edge-host's download when there is one. Python: AIROXR_PYTHON, if set.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[ $# -ge 2 ] || { echo "usage: $0 VERSION OUT [--selftest-fail]" >&2; exit 2; }
VERSION="$1"
OUT="$2"
FAIL=0
[ "${3:-}" = "--selftest-fail" ] && FAIL=1
case "$VERSION" in
    *[!A-Za-z0-9.+-]*|"") echo "build-linux-image: bad version '$VERSION'" >&2; exit 2 ;;
esac

BUILD="${AIROXR_IMAGE_BUILD:-$REPO/build/linux-image}"
mkdir -p "$BUILD"
DEFCONFIG="$BUILD/image_defconfig"
{
    cat "$REPO/configs/edge_defconfig"
    echo "CONFIG_AIROXR_UPDATE_VERSION=\"$VERSION\""
    [ "$FAIL" = 1 ] && echo "CONFIG_AIROXR_UPDATE_SELFTEST_FAIL=y"
} > "$DEFCONFIG.new"
# Only a changed defconfig reconfigures (and rebuilds) anything.
cmp -s "$DEFCONFIG.new" "$DEFCONFIG" 2>/dev/null && rm "$DEFCONFIG.new" || mv "$DEFCONFIG.new" "$DEFCONFIG"

EXTRA=()
# Kconfig needs kconfiglib (requirements-dev.txt): the Python that has it.
[ -n "${AIROXR_PYTHON:-}" ] && EXTRA+=("-DPython3_EXECUTABLE=$(command -v "$AIROXR_PYTHON")")
if [ -d "$REPO/build/edge-host/_deps/zenohpico-src" ]; then
    EXTRA+=("-DFETCHCONTENT_SOURCE_DIR_ZENOHPICO=$REPO/build/edge-host/_deps/zenohpico-src")
fi
cmake -S "$REPO" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DAIROXR_BUILD_TESTS=OFF \
    -DAIROXR_DEFCONFIG="$DEFCONFIG" "${EXTRA[@]}" >/dev/null
cmake --build "$BUILD" --target base_controller -j"$(nproc)" >/dev/null
mkdir -p "$(dirname "$OUT")"
strip -o "$OUT" "$BUILD/apps/base_controller/linux/base_controller"
GOT="$("$OUT" --version)"
[ "$GOT" = "base_controller $VERSION" ] || { echo "build-linux-image: $OUT says '$GOT'" >&2; exit 1; }
echo "build-linux-image: $OUT ($GOT$([ "$FAIL" = 1 ] && echo ', self-test fails'), $(stat -c %s "$OUT") bytes)"
