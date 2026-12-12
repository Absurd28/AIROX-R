#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Boot an AIROX-R Edge image (edge/image/build-qemu.sh) in QEMU's arm64 virt
# machine, in the background.
#
#   edge/image/run-qemu.sh overlay IMAGE DISK
#       Make DISK, a copy-on-write layer over IMAGE, so runs never change it.
#   edge/image/run-qemu.sh start DISK LOG
#       Boot DISK with the console in LOG. Prints QEMU's process id. The guest
#       is reached on the host through user networking:
#         SSH    127.0.0.1:${AIROXR_EDGE_SSH_PORT:-2222}   -> guest 22
#         Zenoh  127.0.0.1:${AIROXR_EDGE_ZENOH_PORT:-7448} -> guest 7447 (its router)
#       and the guest reaches the host at 10.0.2.2.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$HERE/common.sh"
edge_find_qemu

case "${1:-}" in
    overlay)
        [ $# -eq 3 ] || { echo "usage: run-qemu.sh overlay IMAGE DISK" >&2; exit 2; }
        "$EDGE_QEMU_IMG" create -q -f qcow2 -F qcow2 -b "$(readlink -f "$2")" "$3"
        ;;
    start)
        [ $# -eq 3 ] || { echo "usage: run-qemu.sh start DISK LOG" >&2; exit 2; }
        edge_firmware
        edge_qemu_args "$2"
        ssh_port="${AIROXR_EDGE_SSH_PORT:-2222}"
        zenoh_port="${AIROXR_EDGE_ZENOH_PORT:-7448}"
        setsid "$EDGE_QEMU" "${EDGE_ARGS[@]}" \
            -netdev "user,id=n0,hostfwd=tcp:127.0.0.1:$ssh_port-:22,hostfwd=tcp:127.0.0.1:$zenoh_port-:7447" \
            -device virtio-net-pci,netdev=n0,romfile= -serial "file:$3" < /dev/null > "$3.qemu" 2>&1 &
        echo $!
        ;;
    *)
        sed -n 3,14p "${BASH_SOURCE[0]}" >&2
        exit 2
        ;;
esac
