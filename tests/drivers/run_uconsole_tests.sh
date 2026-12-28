#!/bin/sh
# Host ASan/UBSan tests for the pure uConsole helpers (AXP228 bit-banged I2C and
# decoding, DSI timing/clock/D-PHY/DMA math, cwu50 panel tables, OCP8178
# backlight framing, pin reservations).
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
