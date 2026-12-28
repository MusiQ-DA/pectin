#!/usr/bin/env bash
# Back up the Debian/Ubuntu installation on a ClockworkPi uConsole (CM5 + NVMe) before
# trying Pectin. Run this ON the uConsole while Debian/Ubuntu is running.
#
# It saves:
#   - a full, compressed, byte-exact image of the whole boot disk (unless --config-only)
#   - the partition table, filesystem metadata, boot firmware, EEPROM config and
#     package selections so the installation can be inspected or reconstructed
#   - optionally a tarball of /home and /root
#
# Example:
#   sudo ./backup-ubuntu.sh /media/$USER/BACKUP
#   sudo ./backup-ubuntu.sh /mnt/usb/backups --config-only
#
# The destination must NOT be on the disk being backed up.

set -Eeuo pipefail

PROG=$(basename "$0")
VERSION=1
STAMP=$(date +%Y%m%d-%H%M%S)

usage() {
    cat <<EOF
Usage: sudo ./$PROG DEST_DIR [options]

Back up the running Debian/Ubuntu system's boot disk to DEST_DIR.

Options:
  --device DEV        Whole-disk device to back up (default: disk containing /)
  --config-only       Skip the full disk image; save metadata, /boot/firmware,
                      /etc and (with --include-home) /home and /root
  --include-home      Also create metadata/home-and-etc.tar.gz
  --compression C     zstd (default), gzip or none
  --allow-small       Do not stop when free space looks insufficient
  --help              Show this help

DEST_DIR can be a mounted USB drive, an SD card, an NFS/SMB share or any
directory on another disk. The script refuses to write onto the disk it is
backing up. Run it with sudo: reading the block device and some network
configuration files requires root.
EOF
}

die() { echo "error: $*" >&2; exit 1; }
info() { echo "==> $*"; }
warn() { echo "warning: $*" >&2; }

DEST=""
DEVICE=""
CONFIG_ONLY=0
INCLUDE_HOME=0
COMPRESSION=zstd
ALLOW_SMALL=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --device) [[ $# -ge 2 ]] || die "--device needs an argument"; DEVICE=$2; shift 2 ;;
        --config-only) CONFIG_ONLY=1; shift ;;
        --include-home) INCLUDE_HOME=1; shift ;;
        --compression) [[ $# -ge 2 ]] || die "--compression needs an argument"; COMPRESSION=$2; shift 2 ;;
        --allow-small) ALLOW_SMALL=1; shift ;;
        --help|-h) usage; exit 0 ;;
        --) shift; break ;;
        -*) die "unknown option: $1 (try --help)" ;;
        *) [[ -z "$DEST" ]] || die "unexpected argument: $1"; DEST=$1; shift ;;
    esac
done

[[ -n "$DEST" ]] || { usage >&2; exit 2; }
[[ $EUID -eq 0 ]] || die "run this script with sudo (needs to read the disk and /etc/NetworkManager)"
[[ -d "$DEST" ]] || die "destination directory does not exist: $DEST (mount the backup drive first)"

case "$COMPRESSION" in
    zstd) command -v zstd >/dev/null || die "zstd not found (apt install zstd) or use --compression gzip" ;;
    gzip) command -v gzip >/dev/null || die "gzip not found" ;;
    none) ;;
    *) die "--compression must be zstd, gzip or none" ;;
esac

# --- identify the source disk ------------------------------------------------
if [[ -z "$DEVICE" ]]; then
    root_src=$(findmnt -n -o SOURCE /)
    [[ -n "$root_src" ]] || die "cannot determine the root filesystem source"
    # /dev/nvme0n1p2 -> nvme0n1; /dev/mmcblk0p2 -> mmcblk0; /dev/sda2 -> sda
    parent=$(lsblk -n -o PKNAME "$root_src" 2>/dev/null | head -n1 || true)
    if [[ -n "$parent" ]]; then
        DEVICE="/dev/$parent"
    else
        DEVICE="$root_src"
    fi
fi

[[ -b "$DEVICE" ]] || die "not a block device: $DEVICE"
[[ "$(lsblk -ndo TYPE "$DEVICE")" == "disk" ]] || die "$DEVICE is not a whole disk; pass the whole-disk device (e.g. /dev/nvme0n1)"
DEVICE=$(readlink -f "$DEVICE")

dev_bytes=$(blockdev --getsize64 "$DEVICE")
dev_size_h=$(numfmt --to=iec-i --suffix=B "$dev_bytes" 2>/dev/null || echo "$dev_bytes bytes")

# --- make sure the destination is on a different disk -----------------------
dest_src=$(findmnt -n -o SOURCE -T "$DEST")
dest_disk=""
if [[ -n "$dest_src" && -b "$dest_src" ]]; then
    dest_parent=$(lsblk -n -o PKNAME "$dest_src" 2>/dev/null | head -n1 || true)
    if [[ -n "$dest_parent" ]]; then
        dest_disk="/dev/$dest_parent"
    else
        dest_disk="$dest_src"
    fi
fi
if [[ -n "$dest_disk" && "$(readlink -f "$dest_disk")" == "$DEVICE" ]]; then
    if [[ $CONFIG_ONLY -eq 0 ]]; then
        die "destination $DEST is on $DEVICE, the disk being backed up. Use another drive."
    fi
    warn "config-only metadata is written to the same disk; the disk image is not copied"
fi

# --- space check -------------------------------------------------------------
dest_avail=$(df -B1 --output=avail "$DEST" | tail -n1 | tr -d ' ')
root_used=$(df -B1 --output=used / | tail -n1 | tr -d ' ')
if [[ $CONFIG_ONLY -eq 0 && $ALLOW_SMALL -eq 0 ]]; then
    # Compressed images are usually close to the used space; keep a margin.
    needed=$(( root_used + root_used / 2 + 2 * 1024 * 1024 * 1024 ))
    if (( dest_avail < needed )); then
        die "only $((dest_avail / 1024 / 1024)) MiB free in $DEST; want about $((needed / 1024 / 1024)) MiB for a compressed image of the used data. Free space, mount another drive, or pass --allow-small / --config-only."
    fi
fi

BACKUP_DIR="$DEST/uconsole-backup-$STAMP"
mkdir -p "$BACKUP_DIR/metadata" "$BACKUP_DIR/image"
chmod 700 "$BACKUP_DIR"
echo "Backing up $DEVICE ($dev_size_h) to $BACKUP_DIR"

model=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null || true)
{
    echo "script_version=$VERSION"
    echo "created=$(date -Is)"
    echo "hostname=$(hostname)"
    echo "kernel=$(uname -r)"
    echo "model=$model"
    echo "device=$DEVICE"
    echo "device_bytes=$dev_bytes"
    echo "root_source=$(findmnt -n -o SOURCE /)"
    echo "compression=$COMPRESSION"
    echo "config_only=$CONFIG_ONLY"
} > "$BACKUP_DIR/metadata/backup-info.txt"

save() {
    # save NAME COMMAND...
    local out="$BACKUP_DIR/metadata/$1"; shift
    if command -v "$1" >/dev/null 2>&1; then
        { "$@" ; } > "$out" 2>&1 || true
    fi
}

info "Collecting system metadata"
{
    uname -a
    cat /etc/os-release 2>/dev/null || true
} > "$BACKUP_DIR/metadata/os-release.txt" 2>&1 || true
lsblk -a -o NAME,MAJ:MIN,SIZE,TYPE,FSTYPE,LABEL,PARTUUID,UUID,MOUNTPOINTS > "$BACKUP_DIR/metadata/lsblk.txt" 2>&1 || true
findmnt -a > "$BACKUP_DIR/metadata/findmnt.txt" 2>&1 || true
blkid > "$BACKUP_DIR/metadata/blkid.txt" 2>&1 || true
save sfdisk-dump.txt sfdisk --dump "$DEVICE"
save fdisk.txt fdisk -l "$DEVICE"
save parted.txt parted -s "$DEVICE" unit s print
if command -v sgdisk >/dev/null 2>&1; then
    sgdisk --backup="$BACKUP_DIR/metadata/gpt-backup.bin" "$DEVICE" >/dev/null 2>&1 || true
fi
save dpkg-selections.txt dpkg --get-selections
save apt-manual.txt apt-mark showmanual
save systemd-enabled.txt systemctl list-unit-files --state=enabled
save modules.txt lsmod
save pcie.txt lspci -nn
save usb.txt lsusb
save kernel-packages.txt dpkg-query -W 'linux-image*' 'linux-headers*' 2>/dev/null
save eeprom-config.txt rpi-eeprom-config
if command -v vcgencmd >/dev/null 2>&1; then
    vcgencmd bootloader_config > "$BACKUP_DIR/metadata/bootloader_config.txt" 2>&1 || true
    vcgencmd version > "$BACKUP_DIR/metadata/vcgencmd-version.txt" 2>&1 || true
fi

# Copy configuration and boot files. /boot/firmware is small and holds
# config.txt, cmdline.txt, overlays and the kernel command line.
info "Copying /etc, /boot/firmware and package sources"
mkdir -p "$BACKUP_DIR/metadata/etc" "$BACKUP_DIR/metadata/boot-firmware"
cp -a /etc/fstab "$BACKUP_DIR/metadata/etc/" 2>/dev/null || true
for d in apt netplan NetworkManager/system-connections wpa_supplicant systemd/network default kernel modprobe.d modules-load.d cloud; do
    [[ -e "/etc/$d" ]] && cp -a "/etc/$d" "$BACKUP_DIR/metadata/etc/" 2>/dev/null || true
done
if [[ -d /boot/firmware ]]; then
    cp -a /boot/firmware/. "$BACKUP_DIR/metadata/boot-firmware/" 2>/dev/null || true
fi
if [[ -d /boot ]]; then
    cp -a /boot/config.txt "$BACKUP_DIR/metadata/boot-firmware/" 2>/dev/null || true
    cp -a /boot/cmdline.txt "$BACKUP_DIR/metadata/boot-firmware/" 2>/dev/null || true
fi

# A readable copy of the network connections may contain Wi-Fi passwords.
chmod -R go-rwx "$BACKUP_DIR/metadata" 2>/dev/null || true

if [[ $INCLUDE_HOME -eq 1 ]]; then
    info "Archiving /home and /root (excluding caches)"
    tar -C / -czf "$BACKUP_DIR/metadata/home-and-etc.tar.gz" \
        --exclude='*/.cache' --exclude='*/.local/share/Trash' \
        --exclude='*/.npm/_cacache' --exclude='*/.cargo/registry' \
        home root etc 2>/dev/null || warn "some files could not be archived"
fi

# --- full disk image ---------------------------------------------------------
IMAGE_REL=""
IMAGE_DESC="(no disk image: this was a --config-only backup)"
if [[ $CONFIG_ONLY -eq 0 ]]; then
    case "$COMPRESSION" in
        zstd) IMAGE_NAME="disk.img.zst" ;;
        gzip) IMAGE_NAME="disk.img.gz" ;;
        none) IMAGE_NAME="disk.img" ;;
    esac
    IMAGE="$BACKUP_DIR/image/$IMAGE_NAME"
    IMAGE_REL="image/$IMAGE_NAME"
    IMAGE_DESC="$IMAGE_REL   compressed raw image of the whole disk"
    info "Writing full disk image to $IMAGE (this can take a while)"
    case "$COMPRESSION" in
        zstd)
            dd if="$DEVICE" bs=4M iflag=fullblock status=progress \
                | zstd -T0 -3 -q -o "$IMAGE"
            ;;
        gzip)
            dd if="$DEVICE" bs=4M iflag=fullblock status=progress \
                | gzip -1 > "$IMAGE"
            ;;
        none)
            dd if="$DEVICE" of="$IMAGE" bs=4M iflag=fullblock conv=fsync status=progress
            ;;
    esac
    sync
    info "Checking the compressed image"
    case "$COMPRESSION" in
        zstd) zstd -t -q "$IMAGE" ;;
        gzip) gzip -t "$IMAGE" ;;
        none) ;;
    esac
    ( cd "$BACKUP_DIR" && sha256sum "$IMAGE_REL" > image/SHA256SUMS )
fi

# --- restore instructions ----------------------------------------------------
cat > "$BACKUP_DIR/RESTORE.txt" <<EOF
uConsole Debian/Ubuntu backup
Created: $(date -Is)
Source device: $DEVICE ($dev_size_h)
Model: $model

This backup contains:
  metadata/            partition table, blkid, fstab, /boot/firmware, EEPROM config,
                       package lists and (optionally) home-and-etc.tar.gz
  $IMAGE_DESC

To restore the full disk image:
  1. Boot the uConsole from a microSD card or USB drive running Raspberry Pi OS
     or Ubuntu (do NOT boot from the NVMe disk you are restoring).
  2. Mount the drive that holds this backup directory.
  3. Identify the NVMe whole-disk device, for example /dev/nvme0n1:
       lsblk -o NAME,SIZE,TYPE,MODEL
  4. Run the restore script from the pectin checkout or copy of tools/uconsole:
       sudo ./restore-ubuntu.sh "$BACKUP_DIR" /dev/nvme0n1
     The script checks the image checksum, asks for confirmation and writes the
     image back with dd. It will refuse to target the disk you booted from.
  5. The Raspberry Pi CM5 bootloader lives in the module's EEPROM/SPI, not on
     the disk. If you changed BOOT_ORDER or other EEPROM settings, compare
     metadata/eeprom-config.txt with \`rpi-eeprom-config\` and restore them with
     \`sudo rpi-eeprom-config --apply metadata/eeprom-config.txt\` (only if the
     firmware version matches; otherwise edit the settings manually).
  6. Reboot from the NVMe disk.

For a --config-only backup there is no disk image; use metadata/ and
metadata/home-and-etc.tar.gz to reinstall Ubuntu and copy your files back.
EOF

echo
echo "Backup finished: $BACKUP_DIR"
du -sh "$BACKUP_DIR" 2>/dev/null || true
echo "Keep $BACKUP_DIR on a separate drive before touching the NVMe disk."
