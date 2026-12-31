#!/bin/sh
# The record of the last suspend to RAM and the conditions for one.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
root="$here/../.."
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I"$root/drivers/power" -I"$root/drivers/storage" -I"$root/drivers/storage/nvme" -I"$root/kernel/runtime" -I"$root/platform/bcm2712" \
    -I"${1:-$root/build/output/work/objects}" "$here/suspend_host_test.cpp" -o "$tmp/suspend"
"$tmp/suspend"
"$tmp/suspend" wanted
"$tmp/suspend" wanted supported
"$tmp/suspend" wanted supported unread
"$tmp/suspend" wanted supported other memory
