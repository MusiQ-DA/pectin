#!/usr/bin/env bash
# Update an existing Pectin microSD installation in place (no full erase).
#
# Copies the new BOOT kernel, device trees and overlays, and the PectinMetal.bundle
# of the same build. The two must match, so without access to the macOS Data volume
# nothing is changed. Keeps cmdline.txt, config.txt, the account, apps and files.
# To update a running uConsole instead, use update-over-ssh.sh.
#
# Usage:
#   ./update-pectin-sd.sh [--disk diskN] [--runtime build/output]

set -Eeuo pipefail

PROG=$(basename "$0")
DISK=""
RUNTIME="build/output"

usage() {
    cat <<USAGE
Usage: ./$PROG [--disk diskN] [--runtime DIR]

Incrementally update a Pectin microSD card on macOS.

Options:
  --disk diskN      SD card whole disk (default: detect Built In SDXC Reader)
  --runtime DIR     Runtime output directory (default: build/output)
  --help            Show this help
USAGE
}

die() { echo "error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --disk) [[ $# -ge 2 ]] || die "--disk needs an argument"; DISK=$2; shift 2 ;;
        --runtime) [[ $# -ge 2 ]] || die "--runtime needs an argument"; RUNTIME=$2; shift 2 ;;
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

BUNDLE="$RUNTIME/Library/GPUBundles/PectinMetal.bundle"
[[ -f "$BUNDLE/Contents/MacOS/PectinMetal" ]] || die "missing $BUNDLE"

# The macOS Data volume holds the graphics driver. See tools/prepare/install.sh.
CONTAINER=$(diskutil list "/dev/$DISK" | awk '/Apple_APFS / {for (i = 1; i < NF; i++) if ($i == "Container") {print $(i + 1); exit}}')
[[ "$CONTAINER" =~ ^disk[0-9]+$ ]] || die "no macOS container found on /dev/$DISK"
DATA_PART=$(diskutil apfs list "$CONTAINER" | awk '/\(Data\)/ {for (i = 1; i <= NF; i++) if ($i ~ /^disk[0-9]+s[0-9]+$/) {print $i; exit}}')
[[ -n "$DATA_PART" ]] || die "no macOS Data volume found on /dev/$DISK"
diskutil mount "/dev/$DATA_PART" >/dev/null || die "could not mount the macOS Data volume"
DATA=$(diskutil info "/dev/$DATA_PART" | awk -F': *' '/Mount Point/ {print $2; exit}')
DRIVER=System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PectinMetal.bundle/Contents/MacOS/PectinMetal
[[ -n "$DATA" && -e "$DATA/Library/GPUBundles/PectinMetal.bundle" ]] || die "Pectin is not installed on $DATA_PART"

echo "==> Updating the graphics driver on $DATA (sudo required)"
sudo /bin/bash -euc '
    data=$1 bundle=$2 driver=$3
    installed=$data/Library/GPUBundles/PectinMetal.bundle
    mkdir -p "$data/${driver%/*}" "$installed/Contents/MacOS"
    cp -X "$bundle/Contents/MacOS/PectinMetal" "$data/$driver.new"
    cmp "$bundle/Contents/MacOS/PectinMetal" "$data/$driver.new"
    mv -f "$data/$driver.new" "$data/$driver"
    for file in Info.plist Resources/THIRD_PARTY_NOTICES.txt _CodeSignature/CodeResources; do
        cp -X "$bundle/Contents/$file" "$installed/Contents/$file"
    done
    ln -sfn "/$driver" "$installed/Contents/MacOS/PectinMetal"
    chown -R 0:0 "$installed" "$data/${driver%/Contents/*}"
    chmod -R u+rwX,go+rX,go-w "$installed" "$data/${driver%/Contents/*}"
    # Without this the built-in panel stays on the startup logo. See "Framebuffer format" in docs/runtime.md.
    compositor=$data/Library/Preferences/com.apple.WindowServer.plist
    [ -f "$compositor" ] || plutil -create binary1 "$compositor"
    plutil -replace CAEnableDeepFramebuffer -bool false "$compositor"
    chown 0:0 "$compositor"
    chmod 644 "$compositor"
' - "$DATA" "$BUNDLE" "$DRIVER"
sync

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

echo "==> Unmounting and ejecting /dev/$DISK"
if [[ $MOUNTED -eq 1 ]]; then diskutil unmount "$MOUNT" >/dev/null 2>&1 || true; fi
diskutil eject "/dev/$DISK" >/dev/null 2>&1 || true
echo "Done. Insert the microSD into the uConsole and boot."
