#!/bin/sh
# Host ASan/UBSan tests for the DWC2 USB host engine.
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$H/../../drivers/usb" "$H/dwc2_host_test.cpp" -o "$W/dwc2_host_test"
"$W/dwc2_host_test"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-missing-designated-field-initializers \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$H/../../drivers/usb" "$H/usb_restore_test.cpp" -o "$W/usb_restore_test"
"$W/usb_restore_test"
