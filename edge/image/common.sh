# SPDX-License-Identifier: Apache-2.0
# Shared by edge/image/*.sh: the pinned Ubuntu files and QEMU for arm64.

# Ubuntu 26.04 LTS server cloud image for arm64, release 20261129. SHA-256
# from SHA256SUMS, whose signature (UEC Image Automatic Signing Key,
# D2EB 4462 6FDD C30B 513D 5BB7 1A5D 6C4C 7DB8 7C81) was checked on 12 Dec 2026.
EDGE_CLOUD_IMG_URL="https://cloud-images.ubuntu.com/releases/resolute/release-20261129/ubuntu-26.04-server-cloudimg-arm64.img"
EDGE_CLOUD_IMG_SHA256=acb311a9343b123eab094ffd2bc21ba29dea96a39d40f24f0aff3feef1492a89
# UEFI firmware for QEMU's arm64 virt machine (Ubuntu's edk2 build). SHA-256
# from the resolute-security archive index, checked on 12 Dec 2026.
EDGE_EFI_DEB_URL="http://security.ubuntu.com/ubuntu/pool/main/e/edk2/qemu-efi-aarch64_2025.11-3ubuntu7.3_all.deb"
EDGE_EFI_DEB_SHA256=54c19251290402c23418ec0ed644dfa228c6b5653dbef22ab3e394eeaf740b2b

# Ubuntu 26.04.1 LTS preinstalled server image for the Raspberry Pi (arm64,
# Pi 5 supported). SHA-256 from cdimage's SHA256SUMS, whose signature (Ubuntu
# CD Image Automatic Signing Key (2012), 8439 38DF 228D 22F7 B374 2BC0 D94A
# A3F0 EFE2 1092) was checked on 12 Dec 2026.
EDGE_RASPI_IMG_URL="https://cdimage.ubuntu.com/releases/26.04.1/release/ubuntu-26.04.1-preinstalled-server-arm64+raspi.img.xz"
EDGE_RASPI_IMG_SHA256=d59ef9c6e85b906995501f166d00726ab80b59be7b65cdeac0fa31b996053e13

EDGE_DL="${AIROXR_EDGE_DL:-$HOME/.cache/airoxr-edge/dl}"

# fetch_verified URL SHA256 DEST: download once, check, keep.
fetch_verified() {
    local url="$1" sha="$2" dest="$3"
    if [ -f "$dest" ] && echo "$sha  $dest" | sha256sum -c --quiet - 2>/dev/null; then
        return 0
    fi
    mkdir -p "$(dirname "$dest")"
    curl -sSLf --retry 3 -o "$dest.part" "$url"
    echo "$sha  $dest.part" | sha256sum -c --quiet -
    mv "$dest.part" "$dest"
}

# QEMU for arm64: AIROXR_QEMU_AARCH64, else on PATH, else the Zephyr SDK's.
edge_find_qemu() {
    local q="${AIROXR_QEMU_AARCH64:-}"
    if [ -z "$q" ]; then
        q="$(command -v qemu-system-aarch64 || true)"
    fi
    if [ -z "$q" ]; then
        q="$(ls "$HOME"/zephyr-sdk-*/hosttools/sysroots/x86_64-pokysdk-linux/usr/bin/qemu-system-aarch64 2>/dev/null | tail -1 || true)"
    fi
    [ -x "$q" ] || { echo "edge: no qemu-system-aarch64 (set AIROXR_QEMU_AARCH64)" >&2; return 1; }
    EDGE_QEMU="$q"
    EDGE_QEMU_IMG="$(dirname "$q")/qemu-img"
    [ -x "$EDGE_QEMU_IMG" ] || EDGE_QEMU_IMG="$(command -v qemu-img)"
}

# The firmware (code and an empty variable store), unpacked from Ubuntu's
# package without root.
edge_firmware() {
    local deb="$EDGE_DL/$(basename "$EDGE_EFI_DEB_URL")" dir="$EDGE_DL/efi"
    fetch_verified "$EDGE_EFI_DEB_URL" "$EDGE_EFI_DEB_SHA256" "$deb"
    if [ ! -f "$dir/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd" ]; then
        rm -rf "$dir" && mkdir -p "$dir" && dpkg-deb -x "$deb" "$dir"
    fi
    EDGE_EFI_CODE="$dir/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd"
    EDGE_EFI_VARS="$dir/usr/share/AAVMF/AAVMF_VARS.fd"
    [ -f "$EDGE_EFI_CODE" ] && [ -f "$EDGE_EFI_VARS" ]
}

edge_cloud_image() {
    EDGE_BASE_IMG="$EDGE_DL/$(basename "$EDGE_CLOUD_IMG_URL")"
    fetch_verified "$EDGE_CLOUD_IMG_URL" "$EDGE_CLOUD_IMG_SHA256" "$EDGE_BASE_IMG"
}

# A free TCP port on the host.
edge_free_port() {
    python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}

# QEMU arguments for the arm64 virt machine, with software emulation (TCG)
# on an x86 host. The CPU is a Cortex-A76, the Raspberry Pi 5's core; this
# QEMU's firmware hangs with -cpu max. Each disk keeps its own UEFI variable
# store beside it (<disk>.vars.fd), so boot entries survive reboots.
edge_qemu_args() {  # edge_qemu_args DISK -> EDGE_ARGS array
    local vars="${1%.qcow2}.vars.fd"
    [ -f "$vars" ] || cp "$EDGE_EFI_VARS" "$vars"
    EDGE_ARGS=(-M virt -cpu cortex-a76 -smp "${AIROXR_EDGE_CPUS:-4}"
               -m "${AIROXR_EDGE_MEM:-2048}" -accel tcg,thread=multi
               -drive "if=pflash,format=raw,readonly=on,file=$EDGE_EFI_CODE"
               -drive "if=pflash,format=raw,file=$vars"
               -drive "if=virtio,file=$1,format=qcow2" -device virtio-rng-pci
               -nographic -monitor none)
}
