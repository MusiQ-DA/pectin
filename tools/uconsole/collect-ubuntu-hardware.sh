#!/usr/bin/env bash
# Collect read-only hardware facts from the uConsole's running Ubuntu system.
# Run this before implementing or tuning the Pectin uConsole drivers, and before
# replacing Ubuntu on the NVMe.
#
# Example:
#   ./collect-ubuntu-hardware.sh
#   sudo ./collect-ubuntu-hardware.sh /tmp/uconsole-facts --probe-axp
#
# The output is a timestamped directory of text files. Nothing is modified.

set -Eeuo pipefail

PROG=$(basename "$0")
STAMP=$(date +%Y%m%d-%H%M%S)
OUT=""
PROBE_AXP=0

usage() {
    cat <<EOF
Usage: ./$PROG [OUTPUT_PARENT] [options]

Collect read-only hardware and configuration facts from the running uConsole
Ubuntu installation.

Options:
  --probe-axp     Also scan I2C buses for the AXP228 at 0x34 and read its chip
                  ID register (requires root and i2c-tools; opt-in because it
                  actively probes the bus)
  --help          Show this help

Default OUTPUT_PARENT is the current directory. A directory named
uconsole-facts-YYYYMMDD-HHMMSS is created inside it.
EOF
}

die() { echo "error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --probe-axp) PROBE_AXP=1; shift ;;
        --help|-h) usage; exit 0 ;;
        -*) die "unknown option: $1 (try --help)" ;;
        *) [[ -z "$OUT" ]] || die "unexpected argument: $1"; OUT=$1; shift ;;
    esac
done

PARENT=${OUT:-$PWD}
[[ -d "$PARENT" ]] || die "output parent directory does not exist: $PARENT"
DEST="$PARENT/uconsole-facts-$STAMP"
mkdir -p "$DEST"
echo "Collecting read-only uConsole facts into $DEST"

save() {
    # save FILE COMMAND...
    local file="$DEST/$1"; shift
    if command -v "$1" >/dev/null 2>&1; then
        { "$@"; } > "$file" 2>&1 || true
    fi
}

save_sh() {
    # save_sh FILE SHELL_SNIPPET
    local file="$DEST/$1"
    { bash -c "$2"; } > "$file" 2>&1 || true
}

# --- system / board / firmware ----------------------------------------------
save uname.txt uname -a
save os-release.txt cat /etc/os-release
save model.txt cat /proc/device-tree/model
save compatible.txt cat /proc/device-tree/compatible
save board-revision.txt vcgencmd get_config int
save firmware-version.txt vcgencmd version
save bootloader-config.txt rpi-eeprom-config
save bootloader-version.txt vcgencmd bootloader_version
save boot-config.txt cat /boot/firmware/config.txt
save boot-cmdline.txt cat /boot/firmware/cmdline.txt
save boot-overlays.txt ls -la /boot/firmware/overlays
save kernel-cmdline.txt cat /proc/cmdline
save lsmod.txt lsmod
save dkms-status.txt dkms status
save dpkg-uconsole.txt bash -c "dpkg -l | grep -Ei 'linux-image|uconsole|clockwork|axp|panel|ocp8178|dkms' || true"
save dtc-decompile.txt bash -c "command -v dtc >/dev/null && dtc -I fs -O dts /proc/device-tree 2>/dev/null || echo 'dtc not installed'"
save device-tree-axp.txt bash -c "find /proc/device-tree -iname '*axp*' -o -iname '*cwu50*' -o -iname '*panel*' -o -iname '*dsi*' 2>/dev/null | head -100"
save dmesg-filtered.txt bash -c "dmesg 2>/dev/null | grep -Ei 'axp|cwu50|panel|dsi|backlight|ocp8178|rp1|nvme|thermal|wifi|brcmfmac|uconsole' | tail -400"

# --- power / AXP228 / battery ------------------------------------------------
# shellcheck disable=SC2016
save_sh power-supply.txt '
for d in /sys/class/power_supply/*; do
    [ -e "$d" ] || continue
    echo "== $d"
    for f in type online status present capacity voltage_now current_now power_now charge_now charge_full charge_full_design energy_now energy_full energy_full_design temp health uevent; do
        [ -r "$d/$f" ] && { printf "%s: " "$f"; cat "$d/$f"; }
    done
done
'
save upower.txt upower -d
# shellcheck disable=SC2016
save_sh i2c-devices.txt '
ls -l /sys/bus/i2c/devices 2>/dev/null || true
for d in /sys/bus/i2c/devices/*; do
    [ -e "$d/name" ] || continue
    printf "%s: " "$d"; cat "$d/name"
done
'
save i2cdetect-list.txt i2cdetect -l
# shellcheck disable=SC2016
save_sh gpio-debug.txt '
[ -r /sys/kernel/debug/gpio ] && cat /sys/kernel/debug/gpio || echo "no /sys/kernel/debug/gpio"
command -v gpioinfo >/dev/null && gpioinfo 2>/dev/null || true
'

# --- display / panel / backlight / clocks -----------------------------------
# shellcheck disable=SC2016
save_sh backlight.txt '
for d in /sys/class/backlight/*; do
    [ -e "$d" ] || continue
    echo "== $d"
    for f in type scale max_brightness brightness actual_brightness power uevent; do
        [ -r "$d/$f" ] && { printf "%s: " "$f"; cat "$d/$f"; }
    done
done
'
# shellcheck disable=SC2016
save_sh drm.txt '
for d in /sys/class/drm/card*/DSI-* /sys/class/drm/card*/HDMI-*; do
    [ -e "$d" ] || continue
    echo "== $d"
    for f in status enabled modes edid; do
        [ -r "$d/$f" ] || continue
        if [ "$f" = edid ]; then
            printf "edid: "; wc -c < "$d/$f"
        else
            printf "%s: " "$f"; cat "$d/$f"
        fi
    done
done
'
# shellcheck disable=SC2016
save_sh clk-summary.txt '
for f in /sys/kernel/debug/clk/clk_summary; do
    [ -r "$f" ] && { cat "$f"; exit 0; }
done
echo "no clk_summary (needs root/debugfs)"
'
# shellcheck disable=SC2016
save_sh clk-dsi.txt '
grep -Ei "mipi|dsi|dpi|byte|pll_sys|pll_video" /sys/kernel/debug/clk/clk_summary 2>/dev/null || true
'
# shellcheck disable=SC2016
save_sh drm-debug.txt '
find /sys/kernel/debug/dri -maxdepth 3 -type f 2>/dev/null | head -100
'

# --- storage / NVMe ----------------------------------------------------------
save lsblk.txt lsblk -o NAME,MAJ:MIN,SIZE,TYPE,ROTA,TRAN,MODEL,SERIAL,FSTYPE,LABEL,PARTUUID,UUID,MOUNTPOINTS
save blkid.txt blkid
save mount.txt mount
# shellcheck disable=SC2016
save_sh nvme-queue.txt '
for d in /sys/block/nvme*; do
    [ -d "$d" ] || continue
    echo "== $d"
    for f in device/model device/serial queue/logical_block_size queue/physical_block_size queue/rotational queue/nr_requests queue/scheduler queue/write_cache; do
        [ -r "$d/$f" ] && { printf "%s: " "$f"; cat "$d/$f"; }
    done
done
'
save nvme-list.txt nvme list
save nvme-id-ctrl.txt bash -c "command -v nvme >/dev/null && nvme id-ctrl /dev/nvme0 -H 2>/dev/null | head -120 || echo 'nvme-cli not installed'"
save pcie.txt lspci -nn
save lspci-tree.txt lspci -tv

# --- CPU / memory / thermal / network ---------------------------------------
save lscpu.txt lscpu
save meminfo.txt free -h
# shellcheck disable=SC2016
save_sh thermal.txt '
for d in /sys/class/thermal/thermal_zone*; do
    [ -e "$d" ] || continue
    printf "%s: " "$d"
    [ -r "$d/type" ] && printf "%s " "$(cat "$d/type")"
    [ -r "$d/temp" ] && printf "%s" "$(cat "$d/temp")"
    echo
done
vcgencmd measure_temp 2>/dev/null || true
vcgencmd measure_clock arm 2>/dev/null || true
vcgencmd get_throttled 2>/dev/null || true
'
save ip-addr.txt ip -brief addr
# shellcheck disable=SC2016
save_sh wifi.txt '
for d in /sys/class/net/*; do
    [ -e "$d" ] || continue
    [ -e "$d/wireless" ] || continue
    echo "== $d"
    for f in address operstate; do [ -r "$d/$f" ] && { printf "%s: " "$f"; cat "$d/$f"; }; done
done
'
# shellcheck disable=SC2016
save_sh usb.txt '
lsusb 2>/dev/null || true
for d in /sys/bus/usb/devices/*; do
    [ -r "$d/product" ] || continue
    printf "%s: %s %s\n" "$(basename "$d")" "$(cat "$d/product" 2>/dev/null)" "$(cat "$d/manufacturer" 2>/dev/null)"
done
'

# --- optional active AXP probe ----------------------------------------------
if [[ $PROBE_AXP -eq 1 ]]; then
    if [[ $EUID -ne 0 ]]; then
        echo "warning: --probe-axp skipped (run as root)" >&2
    elif ! command -v i2cget >/dev/null 2>&1; then
        echo "warning: --probe-axp skipped (i2c-tools/i2cget not installed)" >&2
    else
        {
            echo "Scanning I2C buses for AXP228 at 0x34 (read-only)..."
            for dev in /sys/bus/i2c/devices/i2c-*; do
                bus=${dev##*-}
                scan=$(i2cdetect -y -r "$bus" 0x34 0x34 2>/dev/null || true)
                if [[ "$scan" == *34* ]]; then
                    echo "== i2c-$bus has a device at 0x34"
                    for reg in 0x00 0x01 0x03 0x10 0x12 0x33 0x36 0x78 0x79 0x7a 0x7b 0x7c 0x7d 0xb9; do
                        printf "reg %s = " "$reg"
                        i2cget -y "$bus" 0x34 "$reg" 2>/dev/null || echo "read failed"
                    done
                fi
            done
        } > "$DEST/axp-probe.txt" 2>&1 || true
    fi
fi

# --- short summary -----------------------------------------------------------
{
    echo "created=$(date -Is)"
    echo "model=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null || true)"
    echo "kernel=$(uname -r)"
    echo "cmdline=$(cat /proc/cmdline 2>/dev/null || true)"
    echo
    echo "-- storage --"
    lsblk -o NAME,SIZE,TYPE,TRAN,MODEL,MOUNTPOINTS 2>/dev/null || true
    echo
    echo "-- power supplies --"
    for d in /sys/class/power_supply/*; do
        [ -e "$d" ] || continue
        printf "%s: type=%s status=%s capacity=%s voltage=%s\n" \
            "$(basename "$d")" \
            "$(cat "$d/type" 2>/dev/null || echo '?')" \
            "$(cat "$d/status" 2>/dev/null || echo '?')" \
            "$(cat "$d/capacity" 2>/dev/null || echo '?')" \
            "$(cat "$d/voltage_now" 2>/dev/null || echo '?')"
    done
    echo
    echo "-- backlight --"
    for d in /sys/class/backlight/*; do
        [ -e "$d" ] || continue
        printf "%s: max=%s brightness=%s\n" "$(basename "$d")" \
            "$(cat "$d/max_brightness" 2>/dev/null || echo '?')" \
            "$(cat "$d/brightness" 2>/dev/null || echo '?')"
    done
    echo
    echo "-- DSI --"
    for d in /sys/class/drm/card*/DSI-*; do
        [ -e "$d" ] || continue
        printf "%s: status=%s enabled=%s modes=%s\n" "$(basename "$d")" \
            "$(cat "$d/status" 2>/dev/null || echo '?')" \
            "$(cat "$d/enabled" 2>/dev/null || echo '?')" \
            "$(tr '\n' ' ' < "$d/modes" 2>/dev/null || echo '?')"
    done
    echo
    echo "-- kernel drivers --"
    lsmod 2>/dev/null | grep -Ei 'axp|panel|ocp8178|uconsole|rp1' || true
} > "$DEST/facts.txt" 2>&1 || true

echo "Done: $DEST"
echo "Review facts.txt first, then keep the directory with your Debian/Ubuntu backup."
