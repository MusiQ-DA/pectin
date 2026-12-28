#!/bin/sh
# Host ASan/UBSan tests for the pure uConsole helpers (AXP228 bit-banged I2C and
# decoding, DSI timing/clock/D-PHY/DMA math, cwu50 panel tables, OCP8178
# backlight framing, pin reservations, HVS/MOP composition).
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=$(dirname -- "$H")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$SRC/../platform/bcm2712" -I "$SRC/../drivers/power" -I "$SRC/../drivers/display" \
    "$H/uconsole_host_test.cpp" -o "$W/uconsole_host_test"
"$W/uconsole_host_test"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
    -I "$SRC/../drivers/display" "$H/writeback_host_test.cpp" -o "$W/writeback_host_test"
"$W/writeback_host_test"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
    -I "$SRC/../drivers/display" "$H/boot_logo_host_test.cpp" -o "$W/boot_logo_host_test"
"$W/boot_logo_host_test" "$SRC/../platform/bcm2712/pectin.rle"
