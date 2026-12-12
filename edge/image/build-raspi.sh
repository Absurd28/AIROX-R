#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the AIROX-R Edge image for the Raspberry Pi 5 from Ubuntu's 26.04.1
# preinstalled raspi image (pinned SHA-256), and check it. Nothing boots it:
# QEMU has no Pi 5 machine (decision 8).
#
#   sudo edge/image/build-raspi.sh --deb airoxr-edge_X_arm64.deb [--out IMG] [--keep]
#
# Needs root (a loop device and a chroot), qemu-user registered with
# binfmt_misc for aarch64 (Ubuntu's qemu-user-binfmt), xz, parted, e2fsprogs and network access. In a
# chroot running under qemu-user it installs the real-time raspi kernel
# (linux-image-raspi-realtime), removes the standard raspi kernel so the
# real-time one is the one on the boot partition, installs the package, and
# adds a first-boot service that reads the operator key from the boot
# partition. Without --keep the image is deleted after the checks.
#
# The operator key: put its 64 hex digits in airoxr-operator.pub on the boot
# partition (system-boot) before the first boot. Network and SSH keys use
# Ubuntu's own network-config and user-data files there.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$HERE/common.sh"
DEB="" OUT="" KEEP=0
while [ $# -gt 0 ]; do
    case "$1" in
        --deb) DEB="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --keep) KEEP=1; shift ;;
        *) echo "usage: $0 --deb DEB [--out IMG] [--keep]" >&2; exit 2 ;;
    esac
done
say() { echo "build-raspi: $*"; }
die() { say "FAILED: $*"; exit 1; }
[ -f "$DEB" ] || die "no package (--deb)"
[ "$(id -u)" = 0 ] || die "needs root (loop device and chroot)"
[ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] || die "qemu-user is not registered with binfmt_misc for aarch64"
OUT="${OUT:-$EDGE_DL/airoxr-edge-26.04.1-raspi-arm64.img}"
MNT="$(mktemp -d)"
LOOP=""

cleanup() {
    set +e
    for m in dev/pts dev proc sys boot/firmware ""; do
        mountpoint -q "$MNT/$m" && umount -l "$MNT/$m"
    done
    [ -n "$LOOP" ] && losetup -d "$LOOP"
    rmdir "$MNT" 2>/dev/null
    [ "$KEEP" = 1 ] || rm -f "$OUT"
}
trap cleanup EXIT

say "fetching Ubuntu's raspi image (checked against the pinned SHA-256)"
XZ="$EDGE_DL/$(basename "$EDGE_RASPI_IMG_URL")"
fetch_verified "$EDGE_RASPI_IMG_URL" "$EDGE_RASPI_IMG_SHA256" "$XZ"
say "unpacking"
xz -dc "$XZ" > "$OUT"
parted -s "$OUT" unit MiB print | sed 's/^/build-raspi:    /'
# The partitions by file system label: system-boot (FAT) and writable (root).
LOOP="$(losetup --find --show --partscan "$OUT")"
udevadm settle 2>/dev/null || true
lsblk -o NAME,SIZE,FSTYPE,LABEL "$LOOP" | sed 's/^/build-raspi:    /'
part_by_label() { blkid -o device -t "LABEL=$1" "$LOOP"p* 2>/dev/null | head -1; }
BOOT_DEV="$(part_by_label system-boot)"
ROOT_DEV="$(part_by_label writable)"
[ -n "$BOOT_DEV" ] && [ -n "$ROOT_DEV" ] || die "no system-boot or writable partition"
ROOT_NUM="${ROOT_DEV##*p}"
say "adding 2 GiB to the root partition ($ROOT_DEV)"
losetup -d "$LOOP"; LOOP=""
truncate -s +2G "$OUT"
parted -s "$OUT" resizepart "$ROOT_NUM" 100%
LOOP="$(losetup --find --show --partscan "$OUT")"
udevadm settle 2>/dev/null || true
ROOT_DEV="${LOOP}p$ROOT_NUM"; BOOT_DEV="$LOOP"p"${BOOT_DEV##*p}"
e2fsck -fy "$ROOT_DEV" > /dev/null || [ $? -le 1 ]
resize2fs "$ROOT_DEV" > /dev/null
mount "$ROOT_DEV" "$MNT"
mkdir -p "$MNT/boot/firmware"
mount "$BOOT_DEV" "$MNT/boot/firmware"
for m in dev dev/pts proc sys; do mount --bind "/$m" "$MNT/$m"; done

# Name resolution in the chroot, and no services started by package scripts.
RESOLV_SAVED=""
if [ -e "$MNT/etc/resolv.conf" ] || [ -L "$MNT/etc/resolv.conf" ]; then
    mv "$MNT/etc/resolv.conf" "$MNT/etc/resolv.conf.airoxr"; RESOLV_SAVED=1
fi
cp /etc/resolv.conf "$MNT/etc/resolv.conf"
printf '#!/bin/sh\nexit 101\n' > "$MNT/usr/sbin/policy-rc.d"
chmod 755 "$MNT/usr/sbin/policy-rc.d"
cp "$DEB" "$MNT/tmp/airoxr-edge.deb"
# Without binfmt's F flag the kernel looks for the interpreter inside the chroot.
BINFMT=/proc/sys/fs/binfmt_misc/qemu-aarch64
INTERP="$(sed -n 's/^interpreter //p' "$BINFMT")"
COPIED_INTERP=""
if ! grep -q '^flags:.*F' "$BINFMT" && [ ! -e "$MNT$INTERP" ]; then
    mkdir -p "$MNT$(dirname "$INTERP")" && cp "$INTERP" "$MNT$INTERP" && COPIED_INTERP="$MNT$INTERP"
fi
say "binfmt: $INTERP ($(sed -n 's/^flags: //p' "$BINFMT"))"

say "installing the real-time raspi kernel and $(basename "$DEB") (qemu-user chroot)"
chroot "$MNT" /usr/bin/env DEBIAN_FRONTEND=noninteractive bash -euxc '
    apt-get update -q
    apt-get install -y -q linux-image-raspi-realtime /tmp/airoxr-edge.deb
    # Only the real-time kernel: the boot partition gets the newest installed one.
    std="$(dpkg-query -W -f="\${Package}\n" "linux-image-*-raspi" "linux-modules-*-raspi" 2>/dev/null || true)"
    apt-get purge -y -q linux-image-raspi linux-raspi $std || true
    apt-get autoremove -y -q
    # flash-kernel (from piboot-try) puts the kernel on the boot partition, in
    # new/. It skips itself in a chroot unless forced and on a host booted
    # with EFI, and takes the board from the device tree, which a chroot does
    # not have.
    FK_FORCE=yes FK_IGNORE_EFI=yes FK_MACHINE="Raspberry Pi 5 Model B Rev 1.0" flash-kernel
    apt-get clean
    rm -f /tmp/airoxr-edge.deb
' > "$EDGE_DL/raspi-chroot.log" 2>&1 || { tail -40 "$EDGE_DL/raspi-chroot.log"; die "installing in the chroot"; }

# On a running Pi, new/ is tried once at the next boot and then becomes
# current/ (piboot-try-validate). This image has never booted, so do what that
# promotion does now: new/ becomes current/ with state "good". The old kernel
# is dropped, not kept as a fallback: its modules were purged.
FW="$MNT/boot/firmware"
[ -f "$FW/new/vmlinuz" ] || { tail -40 "$EDGE_DL/raspi-chroot.log"; die "flash-kernel wrote no new/vmlinuz"; }
rm -rf "$FW/old"
mv "$FW/current" "$FW/old"
mv "$FW/new" "$FW/current"
echo good > "$FW/current/state"
rm -rf "$FW/old"
say "boot partition: current/ is the real-time kernel ($(cat "$FW/current/state"))"

say "adding the first-boot operator key service"
install -m 0755 /dev/stdin "$MNT/usr/lib/airoxr/airoxr-operator-key" <<'SCRIPT'
#!/bin/sh
# Copy the operator key from the boot partition into /etc/airoxr/edge.env once.
set -eu
f=/boot/firmware/airoxr-operator.pub
k="$(tr -dc '0-9a-fA-F' < "$f")"
if [ "${#k}" != 64 ]; then
    echo "airoxr-operator-key: $f does not hold 64 hex digits; the base cannot be armed" >&2
    exit 1
fi
sed -i "s/^#\{0,1\}AIROXR_OPERATOR_KEY=.*/AIROXR_OPERATOR_KEY=$k/" /etc/airoxr/edge.env
mv "$f" "$f.applied"
SCRIPT
cat > "$MNT/etc/systemd/system/airoxr-operator-key.service" <<'UNIT'
[Unit]
Description=AIROX-R: take the operator key from the boot partition
ConditionPathExists=/boot/firmware/airoxr-operator.pub
Before=airoxr-base-controller.service
After=local-fs.target

[Service]
Type=oneshot
ExecStart=/usr/lib/airoxr/airoxr-operator-key

[Install]
WantedBy=multi-user.target
UNIT
chroot "$MNT" systemctl enable airoxr-operator-key.service > /dev/null 2>&1
cat > "$MNT/boot/firmware/airoxr-README.txt" <<'TXT'
AIROX-R Edge (Ubuntu 26.04.1, real-time kernel)

Before the first boot:
- Operator key: put the 64 hex digits of your operator's Ed25519 public key
  in a file named airoxr-operator.pub on this partition. Without it the base
  cannot be armed.
- Network and SSH: edit network-config and user-data here, as for any
  Ubuntu Raspberry Pi image.
TXT

rm -f "$MNT/usr/sbin/policy-rc.d" "$MNT/etc/resolv.conf" ${COPIED_INTERP:+"$COPIED_INTERP"}
[ -n "$RESOLV_SAVED" ] && mv "$MNT/etc/resolv.conf.airoxr" "$MNT/etc/resolv.conf"

say "checking the image"
fails=0
check() { if eval "$2"; then say "   ok: $1"; else say "   NOT OK: $1"; fails=$((fails + 1)); fi; }
status() { chroot "$MNT" dpkg-query -W -f='${Status}' "$1" 2>/dev/null; }
check "airoxr-edge is installed" '[ "$(status airoxr-edge)" = "install ok installed" ]'
check "linux-image-raspi-realtime is installed" '[ "$(status linux-image-raspi-realtime)" = "install ok installed" ]'
kernels="$(ls "$MNT"/boot/vmlinuz-* 2>/dev/null | xargs -n1 basename | tr '\n' ' ')"
say "   kernels in /boot: $kernels"
check "the only kernel is the real-time one" '[ -n "$kernels" ] && ! echo "$kernels" | tr " " "\n" | grep -v "^$" | grep -vq realtime'
rt="$(ls "$MNT"/boot/vmlinuz-*realtime* 2>/dev/null | tail -1)"
check "its config has CONFIG_PREEMPT_RT=y" 'grep -q "^CONFIG_PREEMPT_RT=y" "$MNT/boot/config-${rt##*/vmlinuz-}"'
# Ubuntu 26.04's Pi boot partition has an A/B layout (autoboot.txt, current/,
# maybe new/): every kernel on it must be the real-time one.
kver() {  # the "Linux version" string inside a (possibly gzipped) kernel
    if gzip -t "$1" 2>/dev/null; then zcat "$1"; else cat "$1"; fi | strings | grep -m1 -o "Linux version [^ ]*"
}
say "   boot partition: $(cd "$MNT/boot/firmware" && find . -maxdepth 2 \( -name 'vmlinuz*' -o -name 'initrd*' -o -name 'autoboot.txt' -o -type d \) | sort | tr '\n' ' ')"
[ -f "$MNT/boot/firmware/autoboot.txt" ] && say "   autoboot.txt: $(tr '\n' ' ' < "$MNT/boot/firmware/autoboot.txt")"
fw_kernels="$(find "$MNT/boot/firmware" -name 'vmlinuz*' -type f | sort)"
fw_bad=0
for k in $fw_kernels; do
    v="$(kver "$k" || true)"
    say "   ${k#"$MNT"}: ${v:-no version string}"
    echo "$v" | grep -q raspi-realtime || fw_bad=1
done
check "every kernel on the boot partition is the real-time one" '[ -n "$fw_kernels" ] && [ "$fw_bad" = 0 ]'
check "current/ has the Pi 5 device tree, cmdline.txt and the initrd" \
    '[ -f "$MNT/boot/firmware/current/bcm2712-rpi-5-b.dtb" ] && [ -s "$MNT/boot/firmware/current/cmdline.txt" ] && [ -s "$MNT/boot/firmware/current/initrd.img" ]'
if [ "$fw_bad" != 0 ]; then
    # What should have put the new kernel on the boot partition.
    for d in etc/kernel/postinst.d etc/initramfs/post-update.d; do
        for h in "$MNT/$d"/*; do
            [ -e "$h" ] || continue
            say "   hook /$d/${h##*/} ($(chroot "$MNT" dpkg -S "/$d/${h##*/}" 2>/dev/null | cut -d: -f1 || echo none))"
        done
    done
    grep -a -i -E "flash-kernel|piboot|firmware|tryboot|boot/firmware|skipping|not a|unsupported|machine" \
        "$EDGE_DL/raspi-chroot.log" | head -30 | sed 's/^/build-raspi:    log: /'
fi
check "the services are enabled" \
    '[ "$(systemctl --root="$MNT" is-enabled airoxr-zenohd airoxr-base-controller airoxr-operator-key | tr "\n" " ")" = "enabled enabled enabled " ]'
check "the airoxr user exists" 'grep -q "^airoxr:" "$MNT/etc/passwd"'
# Numbers, not names: the host's /etc/group has no airoxr.
airoxr_gid="$(awk -F: '$1 == "airoxr" {print $3}' "$MNT/etc/group")"
say "   edge.env: $(stat -c "uid %u gid %g mode %a" "$MNT/etc/airoxr/edge.env") (airoxr gid ${airoxr_gid:-none})"
check "edge.env is root:airoxr 0640" '[ -n "$airoxr_gid" ] && [ "$(stat -c "%u:%g %a" "$MNT/etc/airoxr/edge.env")" = "0:$airoxr_gid 640" ]'
check "no operator key is set in the image" '! grep -q "^AIROXR_OPERATOR_KEY=" "$MNT/etc/airoxr/edge.env"'
check "base_controller is an arm64 program" \
    '[ "$(od -An -tu2 -j18 -N2 "$MNT/usr/lib/airoxr/base_controller" | tr -d " ")" = 183 ]'
[ "$fails" = 0 ] || die "$fails checks failed (chroot log: $EDGE_DL/raspi-chroot.log)"
if [ "$KEEP" = 1 ]; then
    say "passed; kept $OUT (not booted: QEMU has no Pi 5)"
else
    say "passed; image discarded (not booted: QEMU has no Pi 5)"
fi
