#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Checks the airoxr-edge package's contents without installing it:
#   - control fields (name, arm64), maintainer scripts and conffiles
#   - every file where the systemd units and the image expect it
#   - the binaries are aarch64 ELF files
#   - file modes: programs 0755, everything else 0644, directories 0755 (a
#     package built on a Windows drive under WSL comes out 0777: build it in
#     a Linux directory, e.g. cmake --preset edge-arm64 -B ~/.cache/airoxr-edge/build)
#   - systemd-analyze verify accepts the units, and systemd-sysusers the user
#
#   tests/edge/check_package.sh [path/to/airoxr-edge_*.deb]
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEB="${1:-}"
if [ -z "$DEB" ]; then
    DEB="$(ls "$REPO"/build/edge-arm64/airoxr-edge_*_arm64.deb 2>/dev/null | tail -1 || true)"
fi
[ -f "$DEB" ] || { echo "check_package: no package (build edge-arm64's package target)" >&2; exit 1; }

fail=0
check() {  # check <description> <command...>
    local what="$1"; shift
    if "$@" >/dev/null 2>&1; then
        echo "check_package: ok   $what"
    else
        echo "check_package: FAIL $what"
        fail=1
    fi
}

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
dpkg-deb -x "$DEB" "$WORK/root"
dpkg-deb -e "$DEB" "$WORK/control"

check "package is airoxr-edge" grep -qx "Package: airoxr-edge" "$WORK/control/control"
check "architecture is arm64" grep -qx "Architecture: arm64" "$WORK/control/control"
for f in postinst prerm postrm conffiles; do
    check "control has $f" test -f "$WORK/control/$f"
done
check "edge.env is a conffile" grep -qx "/etc/airoxr/edge.env" "$WORK/control/conffiles"
check "zenohd.json5 is a conffile" grep -qx "/etc/airoxr/zenohd.json5" "$WORK/control/conffiles"
check "places.toml is a conffile" grep -qx "/etc/airoxr/places.toml" "$WORK/control/conffiles"

for f in usr/lib/airoxr/base_controller usr/lib/airoxr/navigator usr/lib/airoxr/zenohd \
         usr/bin/airoxr-teleop usr/bin/airoxr-update usr/bin/airoxr-log \
         usr/lib/systemd/system/airoxr-zenohd.service \
         usr/lib/systemd/system/airoxr-base-controller.service \
         usr/lib/systemd/system/airoxr-navigator.service usr/lib/sysusers.d/airoxr.conf \
         etc/airoxr/edge.env etc/airoxr/zenohd.json5 etc/airoxr/places.toml \
         usr/share/doc/airoxr-edge/LICENSE; do
    check "has /$f" test -f "$WORK/root/$f"
done
check "the package ships no operator key" \
    bash -c "! grep -Eq '^AIROXR_OPERATOR_KEY=[0-9a-fA-F]' '$WORK/root/etc/airoxr/edge.env'"

is_aarch64() {  # ELF, 64-bit, e_machine 183 (EM_AARCH64)
    python3 -c 'import sys
h = open(sys.argv[1], "rb").read(20)
sys.exit(0 if h[:4] == b"\x7fELF" and h[4] == 2 and int.from_bytes(h[18:20], "little") == 183 else 1)' "$1"
}
for f in usr/lib/airoxr/base_controller usr/lib/airoxr/navigator usr/lib/airoxr/zenohd \
         usr/bin/airoxr-teleop usr/bin/airoxr-update usr/bin/airoxr-log; do
    check "/$f is aarch64" is_aarch64 "$WORK/root/$f"
done

mode_of() { stat -c %a "$1"; }
modes_ok() {
    local bad=0 f m want
    while IFS= read -r -d '' f; do
        m="$(mode_of "$f")"
        case "${f#"$WORK/root"}" in
            /usr/lib/airoxr/base_controller|/usr/lib/airoxr/navigator|/usr/lib/airoxr/zenohd|/usr/bin/*) want=755 ;;
            *) if [ -d "$f" ]; then want=755; else want=644; fi ;;
        esac
        if [ "$m" != "$want" ]; then
            echo "check_package:      ${f#"$WORK/root"} is $m, want $want"
            bad=1
        fi
    done < <(find "$WORK/root" -mindepth 1 -print0)
    return "$bad"
}
if modes_ok; then
    echo "check_package: ok   file modes"
else
    echo "check_package: FAIL file modes"
    fail=1
fi
dpkg-deb -c "$DEB" | awk '{print $2}' | grep -qv '^root/root$' && { echo "check_package: FAIL owners (want root/root)"; fail=1; } \
    || echo "check_package: ok   owners are root/root"

if command -v systemd-analyze >/dev/null 2>&1; then
    # verify resolves units, ExecStart= paths and EnvironmentFile= under
    # --root, and needs the system's own targets there too.
    cp -an /usr/lib/systemd/system/. "$WORK/root/usr/lib/systemd/system/"
    check "systemd-analyze verify accepts the units" \
        systemd-analyze verify --root="$WORK/root" airoxr-zenohd.service airoxr-base-controller.service \
            airoxr-navigator.service
else
    echo "check_package: skip systemd-analyze (not installed)"
fi
if command -v systemd-sysusers >/dev/null 2>&1; then
    check "systemd-sysusers accepts airoxr.conf" \
        systemd-sysusers --dry-run --root="$WORK/root" "$WORK/root/usr/lib/sysusers.d/airoxr.conf"
fi

if [ "$fail" -ne 0 ]; then
    echo "check_package: FAILED ($DEB)"
    exit 1
fi
echo "check_package: passed ($(basename "$DEB"))"
