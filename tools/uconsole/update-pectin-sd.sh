#!/usr/bin/env bash
# Update an existing Pectin microSD installation in place (no full erase).
#
# Copies the new BOOT kernel/device-trees/overlays from build/output/BOOT to the
# card's BOOT partition. Keeps the installed cmdline.txt, config.txt and all
# macOS partitions untouched. Use --bundle to also replace the signed
# PectinMetal.bundle on the mounted Pectin System volume (if writable).
#
# Usage:
#   ./update-pectin-sd.sh [--disk diskN] [--runtime build/output] [--bundle]

set -Eeuo pipefail

PROG=$(basename "$0")
DISK=""
RUNTIME="build/output"
BUNDLE=0

usage() {
    cat <<USAGE
Usage: ./$PROG [--disk diskN] [--runtime DIR] [--bundle]

Incrementally update a Pectin microSD card on macOS.

Options:
  --disk diskN      SD card whole disk (default: detect Built In SDXC Reader)
  --runtime DIR     Runtime output directory (default: build/output)
  --bundle          Also copy Library/GPUBundles/PectinMetal.bundle if the
                    Pectin System volume is mounted and writable
  --help            Show this help
USAGE
}

die() { echo "error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --disk) [[ $# -ge 2 ]] || die "--disk needs an argument"; DISK=$2; shift 2 ;;
        --runtime) [[ $# -ge 2 ]] || die "--runtime needs an argument"; RUNTIME=$2; shift 2 ;;
        --bundle) BUNDLE=1; shift ;;
        --help|-h) usage; exit 0 ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[[ -d "$RUNTIME/BOOT" ]] || die "runtime BOOT directory not found: $RUNTIME/BOOT (run ./pectin-prepare build first)"
[[ -f "$RUNTIME/BOOT/kernel_2712.img" ]] || die "missing $RUNTIME/BOOT/kernel_2712.img"

if [[ -z "$DISK" ]]; then
    for dev in $(diskutil list 2>/dev/null | awk '/^\/dev\/disk[0-9]+ \(/ {print $1}'); do
        if diskutil_info=$(diskutil info "$dev" 2>/dev/null) && grep -qE 'Device / Media Name:.*SDXC Reader|Protocol:.*Secure Digital' <<<"$diskutil_info"; then
            DISK=${dev#/dev/}
            break
        fi
    done
    [[ -n "$DISK" ]] || die "SD card not found; insert it or pass --disk diskN"
fi
DISK=${DISK#/dev/}
[[ "$DISK" =~ ^disk[0-9]+$ ]] || die "invalid disk: $DISK"

# Locate the BOOT partition (EFI/FAT32 volume named BOOT).
BOOT_PART=$(diskutil list "/dev/$DISK" 2>/dev/null | awk '/BOOT/ {print $NF; exit}')
[[ -n "$BOOT_PART" ]] || die "BOOT partition not found on /dev/$DISK"
[[ "$BOOT_PART" =~ ^disk[0-9]+s[0-9]+$ ]] || die "unexpected BOOT partition identifier: $BOOT_PART"

echo "==> Mounting /dev/$BOOT_PART"
MOUNTED=0
if diskutil mount "/dev/$BOOT_PART" >/dev/null 2>&1; then
    MOUNT=$(diskutil info "/dev/$BOOT_PART" | awk -F': *' '/Mount Point/ {print $2; exit}')
    if [[ -n "$MOUNT" && -d "$MOUNT" ]]; then MOUNTED=1; fi
fi

if [[ $MOUNTED -eq 1 ]]; then
    echo "==> Updating BOOT files in $MOUNT"
    cp -f "$RUNTIME/BOOT/kernel_2712.img" "$MOUNT/"
    cp -f "$RUNTIME/BOOT"/bcm2712*.dtb "$MOUNT/"
    cp -f "$RUNTIME/BOOT/armstub8-2712.bin" "$MOUNT/"
    if [[ -d "$RUNTIME/BOOT/overlays" ]]; then
        mkdir -p "$MOUNT/overlays"
        cp -f "$RUNTIME/BOOT/overlays"/*.dtbo "$MOUNT/overlays/" 2>/dev/null || true
    fi
    sync
else
    # macOS sometimes refuses to mount the Pectin FAT32 EFI partition even
    # after fsck_msdos. Copy the partition to a temporary file, edit it with
    # mtools, then write it back with dd (no block-device access in mtools).
    command -v mcopy >/dev/null 2>&1 || die "BOOT mount failed and mtools is not installed (brew install mtools)"
    echo "==> BOOT mount failed; updating a temporary image with mtools (sudo required)"
    export MTOOLS_SKIP_CHECK=1
    tmpdir=$(mktemp -d)
    trap 'rm -rf "$tmpdir"' EXIT
    img="$tmpdir/boot.img"
    rdev="/dev/r$BOOT_PART"
    diskutil unmountDisk "/dev/$DISK" >/dev/null 2>&1 || true
    sudo dd if="$rdev" of="$img" bs=4m
    sudo chown "$(id -u):$(id -g)" "$img"
    mcopy -o -i "$img" "$RUNTIME/BOOT/kernel_2712.img" ::/ < /dev/null
    for f in "$RUNTIME/BOOT"/bcm2712*.dtb "$RUNTIME/BOOT/armstub8-2712.bin"; do
        mcopy -o -i "$img" "$f" ::/ < /dev/null
    done
    if [[ -d "$RUNTIME/BOOT/overlays" ]]; then
        if ! mdir -i "$img" ::/overlays >/dev/null 2>&1 < /dev/null; then
            mmd -i "$img" ::/overlays < /dev/null
        fi
        for f in "$RUNTIME/BOOT/overlays"/*.dtbo; do
            [[ -f "$f" ]] && mcopy -o -i "$img" "$f" ::/overlays/ < /dev/null
        done
    fi
    sudo dd if="$img" of="$rdev" bs=4m conv=fsync
    rm -rf "$tmpdir"
    trap - EXIT
fi

if [[ $BUNDLE -eq 1 ]]; then
    # Pectin System is an APFS volume; mount it if the card exposes it.
    SYSTEM_PART=$(diskutil list "/dev/$DISK" 2>/dev/null | awk '/Pectin System/ {print $NF; exit}')
    if [[ -n "$SYSTEM_PART" ]]; then
        diskutil mount "/dev/$SYSTEM_PART" >/dev/null 2>&1 || true
    fi
    FOUND=""
    for v in /Volumes/*; do
        [[ -d "$v/Library/GPUBundles" ]] || continue
        FOUND=$v
        break
    done
    if [[ -n "$FOUND" && -w "$FOUND/Library/GPUBundles" ]]; then
        echo "==> Updating PectinMetal.bundle on $FOUND"
        rm -rf "$FOUND/Library/GPUBundles/PectinMetal.bundle"
        cp -R "$RUNTIME/Library/GPUBundles/PectinMetal.bundle" "$FOUND/Library/GPUBundles/"
        sync
    else
        echo "warning: Pectin System volume not mounted/writable; bundle not updated" >&2
    fi
fi

echo "==> Unmounting and ejecting /dev/$DISK"
if [[ $MOUNTED -eq 1 ]]; then diskutil unmount "$MOUNT" >/dev/null 2>&1 || true; fi
diskutil eject "/dev/$DISK" >/dev/null 2>&1 || true
echo "Done. Insert the microSD into the uConsole and boot."
