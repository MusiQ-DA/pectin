#!/bin/sh
# Host ASan/UBSan tests for RP1's audio output.
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$H/../../drivers/audio" "$H/rp1_audio_host_test.cpp" -o "$W/rp1_audio_host_test"
"$W/rp1_audio_host_test"
