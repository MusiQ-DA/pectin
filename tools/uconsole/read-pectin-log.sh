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
sudo dd if="/dev/r$DISK" of="$tmp" bs=512 skip="$lba" count=4 2>/dev/null
echo "--- Pectin SD debug log (disk $DISK, LBA $lba) ---"
tr -d '\0' < "$tmp"
echo "--- end ---"
