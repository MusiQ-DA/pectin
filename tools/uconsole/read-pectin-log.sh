#!/usr/bin/env bash
# Read the Pectin bring-up diagnostic log written to the unallocated gap near
# the end of the microSD card (LBA total_blocks - 64, 2 KiB).
#
# Usage: ./read-pectin-log.sh [--disk diskN]

set -Eeuo pipefail
PROG=$(basename "$0")
DISK=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --disk) [[ $# -ge 2 ]] || { echo "error: --disk needs an argument" >&2; exit 2; }; DISK=$2; shift 2 ;;
        --help|-h) echo "Usage: ./$PROG [--disk diskN]"; exit 0 ;;
        *) echo "error: unknown argument: $1" >&2; exit 2 ;;
    esac
done
if [[ -z "${DISK:-}" ]]; then
    for dev in $(diskutil list 2>/dev/null | awk '/^\/dev\/disk[0-9]+ \(/ {print $1}'); do
        info=$(diskutil info "$dev" 2>/dev/null || true)
        if grep -qE 'Device / Media Name:.*SDXC Reader|Protocol:.*Secure Digital' <<<"$info"; then
            DISK=${dev#/dev/}; break
        fi
    done
fi
[[ -n "$DISK" ]] || { echo "error: SD card not found (insert it or pass --disk diskN)" >&2; exit 1; }
DISK=${DISK#/dev/}
total=$(diskutil info "/dev/$DISK" | sed -n 's/.*exactly \([0-9][0-9]*\) 512-Byte-Units.*/\1/p')
[[ -n "$total" ]] || { echo "error: could not determine SD card sector count" >&2; exit 1; }
lba=$(( total - 64 ))
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
sudo -v
sudo dd if="/dev/r$DISK" of="$tmp" bs=512 skip="$lba" count=4
echo "--- Pectin SD debug log (disk $DISK, LBA $lba) ---"
tr -d '\0' < "$tmp"
echo "--- end ---"

# Also verify the installed kernel against the local build, to tell whether the
# in-place update actually reached the card.
if command -v mcopy >/dev/null 2>&1; then
    boot_part=$(diskutil list "/dev/$DISK" 2>/dev/null | awk '/BOOT/ {print $NF; exit}')
    if [[ -n "$boot_part" ]]; then
        bimg=$(mktemp)
        trap 'rm -f "$tmp" "$bimg" "$bimg.kernel"' EXIT
        if ! sudo dd if="/dev/r$boot_part" of="$bimg" bs=4m; then
            echo "--- could not read BOOT partition ($boot_part)" >&2
            exit 1
        fi
        sudo chown "$(id -u):$(id -g)" "$bimg"
        MTOOLS_SKIP_CHECK=1 mcopy -o -i "$bimg" ::/kernel_2712.img "$bimg.kernel" 2>/dev/null || true
        if [[ -f "$bimg.kernel" ]]; then
            sd_hash=$(shasum -a 256 "$bimg.kernel" | awk '{print $1}')
            echo "--- SD BOOT/kernel_2712.img sha256: $sd_hash"
            if [[ -f "$(dirname "$0")/../../build/output/BOOT/kernel_2712.img" ]]; then
                local_hash=$(shasum -a 256 "$(dirname "$0")/../../build/output/BOOT/kernel_2712.img" | awk '{print $1}')
                echo "--- local build/output/BOOT/kernel_2712.img sha256: $local_hash"
                [[ "$sd_hash" == "$local_hash" ]] && echo "--- kernel MATCHES local build" || echo "--- kernel DIFFERS from local build"
            fi
        else
            echo "--- could not read kernel_2712.img from BOOT partition"
        fi
    fi
fi
