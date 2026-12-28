#!/usr/bin/env bash
# Restore a Debian/Ubuntu disk image made by backup-ubuntu.sh onto the uConsole NVMe.
#
# Run this from a live Linux system booted from a microSD card or USB drive,
# with the backup directory mounted. It refuses to write to the disk the live
# system is running from.
#
# Example:
#   sudo ./restore-ubuntu.sh /media/user/BACKUP/uconsole-backup-20261228-120000 /dev/nvme0n1
#
# WARNING: the target disk is completely overwritten.

set -Eeuo pipefail

PROG=$(basename "$0")

usage() {
    cat <<EOF
Usage: sudo ./$PROG BACKUP_DIR TARGET_DEVICE [options]

Write the disk image from a backup created by backup-ubuntu.sh to TARGET_DEVICE.

Options:
  --yes           Skip the interactive confirmation (still checks the target)
  --force         Allow writing to a device smaller than the original disk
  --verify        Read the target back and compare its SHA-256 with the image
  --help          Show this help

BACKUP_DIR is the uconsole-backup-* directory.
TARGET_DEVICE is the whole disk, for example /dev/nvme0n1.
EOF
}

die() { echo "error: $*" >&2; exit 1; }
info() { echo "==> $*"; }
warn() { echo "warning: $*" >&2; }

BACKUP=""
TARGET=""
ASSUME_YES=0
FORCE=0
VERIFY=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --yes|-y) ASSUME_YES=1; shift ;;
        --force) FORCE=1; shift ;;
        --verify) VERIFY=1; shift ;;
        --help|-h) usage; exit 0 ;;
        --) shift; break ;;
        -*) die "unknown option: $1 (try --help)" ;;
        *) if [[ -z "$BACKUP" ]]; then BACKUP=$1; elif [[ -z "$TARGET" ]]; then TARGET=$1; else die "unexpected argument: $1"; fi; shift ;;
    esac
done

[[ -n "$BACKUP" && -n "$TARGET" ]] || { usage >&2; exit 2; }
[[ $EUID -eq 0 ]] || die "run this script with sudo"
[[ -d "$BACKUP" ]] || die "backup directory not found: $BACKUP"
[[ -b "$TARGET" ]] || die "not a block device: $TARGET"
[[ "$(lsblk -ndo TYPE "$TARGET")" == "disk" ]] || die "$TARGET is not a whole disk; pass e.g. /dev/nvme0n1"
TARGET=$(readlink -f "$TARGET")

# --- refuse to overwrite the running system's disk --------------------------
root_src=$(findmnt -n -o SOURCE /)
root_parent=$(lsblk -n -o PKNAME "$root_src" 2>/dev/null | head -n1 || true)
root_disk=""
if [[ -n "$root_parent" ]]; then
    root_disk="/dev/$root_parent"
elif [[ -b "$root_src" ]]; then
    root_disk="$root_src"
fi
if [[ -n "$root_disk" && "$(readlink -f "$root_disk")" == "$TARGET" ]]; then
    die "refusing to overwrite $TARGET: the running system is on it. Boot from a microSD card or USB drive first."
fi

# --- locate and check the image ---------------------------------------------
IMAGE=""
if [[ -f "$BACKUP/image/disk.img.zst" ]]; then
    IMAGE="$BACKUP/image/disk.img.zst"; KIND=zstd
elif [[ -f "$BACKUP/image/disk.img.gz" ]]; then
    IMAGE="$BACKUP/image/disk.img.gz"; KIND=gzip
elif [[ -f "$BACKUP/image/disk.img" ]]; then
    IMAGE="$BACKUP/image/disk.img"; KIND=raw
else
    die "no disk image found under $BACKUP/image (a --config-only backup cannot be restored with this script)"
fi

info "Checking backup image checksum"
if [[ -f "$BACKUP/image/SHA256SUMS" ]]; then
    ( cd "$BACKUP" && sha256sum -c image/SHA256SUMS )
else
    warn "no image/SHA256SUMS in backup; continuing without a stored checksum"
fi

case "$KIND" in
    zstd) command -v zstd >/dev/null || die "zstd not found (apt install zstd)" ;;
    gzip) command -v gzip >/dev/null || die "gzip not found" ;;
    raw) ;;
esac

# Expected original disk size, if recorded, for a sanity check.
orig_bytes=""
if [[ -f "$BACKUP/metadata/backup-info.txt" ]]; then
    orig_bytes=$(sed -n 's/^device_bytes=//p' "$BACKUP/metadata/backup-info.txt" | head -n1)
fi
target_bytes=$(blockdev --getsize64 "$TARGET")
if [[ -n "$orig_bytes" && "$orig_bytes" =~ ^[0-9]+$ ]]; then
    if (( target_bytes < orig_bytes )); then
        if [[ $FORCE -eq 1 ]]; then
            warn "target ($target_bytes bytes) is smaller than the original disk ($orig_bytes bytes); --force given, continuing"
        else
            die "target $TARGET ($target_bytes bytes) is smaller than the original disk ($orig_bytes bytes). Pass --force only if you know the image fits."
        fi
    fi
fi

# --- confirm and unmount -----------------------------------------------------
echo
echo "About to restore:"
echo "  image:  $IMAGE"
echo "  target: $TARGET ($(numfmt --to=iec-i --suffix=B "$target_bytes" 2>/dev/null || echo "$target_bytes bytes"))"
echo "  ALL data on $TARGET will be destroyed."
echo
if [[ $ASSUME_YES -eq 0 ]]; then
    read -r -p "Type the target device path ($TARGET) to confirm: " answer
    [[ "$answer" == "$TARGET" ]] || die "confirmation did not match; nothing written"
fi

mapfile -t parts < <(lsblk -nr -o NAME "$TARGET" | tail -n +2)
for part in "${parts[@]}"; do
    [[ -n "$part" ]] || continue
    if findmnt -rn -S "/dev/$part" >/dev/null 2>&1; then
        die "/dev/$part is mounted; unmount all partitions of $TARGET first"
    fi
done

# --- write image -------------------------------------------------------------
info "Writing image to $TARGET (this can take a while)"
case "$KIND" in
    zstd) zstd -dc -- "$IMAGE" | dd of="$TARGET" bs=4M iflag=fullblock conv=fsync status=progress ;;
    gzip) gzip -dc -- "$IMAGE" | dd of="$TARGET" bs=4M iflag=fullblock conv=fsync status=progress ;;
    raw) dd if="$IMAGE" of="$TARGET" bs=4M iflag=fullblock conv=fsync status=progress ;;
esac
sync
blockdev --rereadpt "$TARGET" 2>/dev/null || partprobe "$TARGET" 2>/dev/null || warn "could not re-read the partition table; reboot before using the disk"

if [[ $VERIFY -eq 1 ]]; then
    info "Verifying written data (reading back the disk)"
    # Hash the uncompressed image and the restored bytes over the same length.
    case "$KIND" in
        zstd) img_hash=$(zstd -dc -- "$IMAGE" | sha256sum | awk '{print $1}') ;;
        gzip) img_hash=$(gzip -dc -- "$IMAGE" | sha256sum | awk '{print $1}') ;;
        raw) img_hash=$(sha256sum "$IMAGE" | awk '{print $1}') ;;
    esac
    if [[ -n "$orig_bytes" && "$orig_bytes" =~ ^[0-9]+$ ]]; then
        dev_hash=$(head -c "$orig_bytes" "$TARGET" | sha256sum | awk '{print $1}')
    else
        dev_hash=$(dd if="$TARGET" bs=4M iflag=fullblock status=none | sha256sum | awk '{print $1}')
    fi
    if [[ "$img_hash" != "$dev_hash" ]]; then
        die "verification failed: image $img_hash != disk $dev_hash"
    fi
    info "Verification passed"
fi

info "Restore finished"
cat <<EOF

The Debian/Ubuntu disk image is back on $TARGET.

If you changed the CM5 EEPROM boot order or other bootloader settings, compare
$BACKUP/metadata/eeprom-config.txt with \`rpi-eeprom-config\` and restore the
settings manually or with \`sudo rpi-eeprom-config --apply FILE\`.

Remove the live microSD/USB drive and reboot into Debian/Ubuntu.
EOF
