#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the AIROX-R Edge image for QEMU's arm64 virt machine, without root.
#
#   edge/image/build-qemu.sh --deb airoxr-edge_*_arm64.deb [--out IMAGE]
#       [--operator-key HEX] [--ssh-key PUBKEY_FILE] [--base-args "ARGS"]
#
# Starts from Ubuntu 26.04's official arm64 cloud image (pinned SHA-256, see
# common.sh) and boots it once in QEMU. cloud-init, seeded over HTTP from this
# host (NoCloud through QEMU's SMBIOS serial), installs the real-time kernel
# (linux-image-realtime) and the airoxr-edge package, writes the operator key
# and base controller arguments into /etc/airoxr/edge.env, turns cloud-init
# off and powers down. The result is a compressed qcow2 file with no backing
# file (default ~/.cache/airoxr-edge/airoxr-edge-26.04-arm64.qcow2).
#
# The operator key and SSH key are given here, never kept in the repository.
# Without --ssh-key the image has no remote login; without --operator-key the
# base cannot be armed. --base-args is for tests (e.g. --fault-injection).
# QEMU emulates arm64 in software, so this takes tens of minutes.
# Environment: AIROXR_QEMU_AARCH64, AIROXR_EDGE_DL, AIROXR_EDGE_BUILD_TIMEOUT
# (seconds, default 5400), AIROXR_EDGE_CPUS, AIROXR_EDGE_MEM.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$HERE/common.sh"

DEB="" OUT="$HOME/.cache/airoxr-edge/airoxr-edge-26.04-arm64.qcow2"
KEY="" SSH_KEY="" BASE_ARGS=""
while [ $# -gt 0 ]; do
    case "$1" in
        --deb) DEB="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --operator-key) KEY="$2"; shift 2 ;;
        --ssh-key) SSH_KEY="$2"; shift 2 ;;
        --base-args) BASE_ARGS="$2"; shift 2 ;;
        *) echo "build-qemu: unknown option $1" >&2; exit 2 ;;
    esac
done
[ -f "$DEB" ] || { echo "build-qemu: --deb airoxr-edge_*_arm64.deb is required" >&2; exit 2; }
if [ -n "$KEY" ] && ! [[ "$KEY" =~ ^[0-9a-fA-F]{64}$ ]]; then
    echo "build-qemu: --operator-key must be 64 hex digits" >&2; exit 2
fi
if [[ "$BASE_ARGS" == *[\"\'\$\`\\\|\&]* ]]; then
    echo "build-qemu: --base-args must not contain quotes, \$, \`, \\, | or &" >&2; exit 2
fi

say() { echo "build-qemu: $*"; }
edge_find_qemu
say "fetching the firmware and Ubuntu's cloud image (checked against pinned SHA-256)"
edge_firmware
edge_cloud_image

WORK="$(mktemp -d)"
pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
    rm -rf "$WORK"
}
trap cleanup EXIT

mkdir -p "$WORK/seed"
cp "$DEB" "$WORK/seed/airoxr-edge.deb"
PORT="$(edge_free_port)"
if [ -n "$SSH_KEY" ]; then
    keys="[\"$(tr -d '\n' < "$SSH_KEY")\"]"
else
    keys="[]"
fi
sed -e "s|@SSH_KEYS@|$keys|" -e "s|@HTTP_PORT@|$PORT|" -e "s|@OPERATOR_KEY@|$KEY|" \
    -e "s|@BASE_ARGS@|$BASE_ARGS|" "$HERE/user-data.in" > "$WORK/seed/user-data"
printf 'instance-id: airoxr-edge-build-%s\nlocal-hostname: airoxr-edge\n' "$(date +%s)" \
    > "$WORK/seed/meta-data"
: > "$WORK/seed/vendor-data"

say "serving the cloud-init seed on port $PORT"
python3 -m http.server "$PORT" --bind 127.0.0.1 --directory "$WORK/seed" \
    > "$WORK/http.log" 2>&1 &
pids+=($!)

# Under software emulation udev can take minutes to name the disk's
# partitions, longer than systemd's 90 s device timeout: /boot and /boot/efi
# then fail to mount and the guest stops in emergency mode. Before the first
# boot, a systemd drop-in raising the timeout to 10 minutes goes into a raw
# copy of the cloud image (debugfs, no root). Only this emulated image has it.
say "adding the emulation drop-in (device timeout 10 min) to a copy of the cloud image"
PATH="$PATH:/usr/sbin:/sbin"
command -v debugfs > /dev/null || { say "FAILED: needs debugfs (e2fsprogs)"; exit 1; }
"$EDGE_QEMU_IMG" convert -O raw "$EDGE_BASE_IMG" "$WORK/base.raw"
ROOT_OFFSET="$(python3 - "$WORK/base.raw" <<'PY'
import struct, sys
with open(sys.argv[1], "rb") as f:
    f.seek(512)
    h = f.read(92)
    assert h[:8] == b"EFI PART", "no GPT"
    lba, n, size = struct.unpack_from("<QII", h, 72)
    f.seek(lba * 512)
    for _ in range(n):
        e = f.read(size)
        if e[56:128].decode("utf-16le").rstrip("\0") == "cloudimg-rootfs":
            print(struct.unpack_from("<Q", e, 32)[0] * 512)
            break
PY
)"
[ -n "$ROOT_OFFSET" ] || { say "FAILED: no cloudimg-rootfs partition in the cloud image"; exit 1; }
printf '[Manager]\n# AIROX-R Edge in QEMU (software emulation): udev is slow to name devices.\nDefaultDeviceTimeoutSec=600\n' \
    > "$WORK/90-airoxr-emulated.conf"
debugfs -w -f - "$WORK/base.raw?offset=$ROOT_OFFSET" > "$WORK/debugfs.log" 2>&1 <<DBG
mkdir /etc/systemd/system.conf.d
sif /etc/systemd/system.conf.d mode 040755
sif /etc/systemd/system.conf.d uid 0
sif /etc/systemd/system.conf.d gid 0
write $WORK/90-airoxr-emulated.conf /etc/systemd/system.conf.d/90-airoxr-emulated.conf
sif /etc/systemd/system.conf.d/90-airoxr-emulated.conf mode 0100644
sif /etc/systemd/system.conf.d/90-airoxr-emulated.conf uid 0
sif /etc/systemd/system.conf.d/90-airoxr-emulated.conf gid 0
DBG
debugfs -R "cat /etc/systemd/system.conf.d/90-airoxr-emulated.conf" "$WORK/base.raw?offset=$ROOT_OFFSET" 2>/dev/null \
    | grep -q "^DefaultDeviceTimeoutSec=600" || { cat "$WORK/debugfs.log"; say "FAILED: the drop-in was not written"; exit 1; }
e2fsck -fn "$WORK/base.raw?offset=$ROOT_OFFSET" > "$WORK/e2fsck.log" 2>&1 \
    || { tail -20 "$WORK/e2fsck.log"; say "FAILED: the edited root file system does not check clean"; exit 1; }

"$EDGE_QEMU_IMG" create -q -f qcow2 -F raw -b "$WORK/base.raw" "$WORK/disk.qcow2" 12G
edge_qemu_args "$WORK/disk.qcow2"
LOG="${OUT%.qcow2}.build.log"
mkdir -p "$(dirname "$OUT")"
say "first boot in QEMU (log: $LOG); this takes a while"
start=$(date +%s)
# AIROXR_EDGE_BUILD_SSH_PORT=N forwards 127.0.0.1:N to the guest's SSH, to
# look inside a slow or stuck build (user ubuntu, the --ssh-key key).
NETDEV="user,id=n0"
[ -n "${AIROXR_EDGE_BUILD_SSH_PORT:-}" ] && NETDEV="$NETDEV,hostfwd=tcp:127.0.0.1:$AIROXR_EDGE_BUILD_SSH_PORT-:22"
timeout "${AIROXR_EDGE_BUILD_TIMEOUT:-5400}" "$EDGE_QEMU" "${EDGE_ARGS[@]}" \
    -netdev "$NETDEV" -device virtio-net-pci,netdev=n0,romfile= \
    -smbios "type=1,serial=ds=nocloud;s=http://10.0.2.2:$PORT/" \
    -serial "file:$LOG" || {
    rc=$?
    if [ "$rc" = 124 ]; then
        say "FAILED: QEMU did not power down within ${AIROXR_EDGE_BUILD_TIMEOUT:-5400} s"
    else
        say "FAILED: QEMU exited with status $rc"
    fi
    tail -30 "$LOG" 2>/dev/null
    exit 1
}
say "QEMU powered down after $(( $(date +%s) - start )) s"
if ! grep -aq "airoxr-edge: provisioned" "$LOG"; then
    say "FAILED: provisioning did not finish"
    grep -a -A30 "provisioning FAILED" "$LOG" || tail -40 "$LOG"
    exit 1
fi
grep -aq "GET /airoxr-edge.deb" "$WORK/http.log" || { say "FAILED: the package was never fetched"; exit 1; }

say "writing $OUT"
"$EDGE_QEMU_IMG" convert -q -c -O qcow2 "$WORK/disk.qcow2" "$OUT.part"
mv "$OUT.part" "$OUT"
say "done: $OUT ($(du -h "$OUT" | cut -f1))"
