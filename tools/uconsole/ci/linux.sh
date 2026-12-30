#!/bin/bash
# Prepare an Ubuntu runner for check.sh: LLVM, and stand-ins for Apple's compiler commands.
# Changes /usr/bin, so use it only on a machine that is thrown away. Usage: linux.sh     (needs sudo)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
sudo apt-get update -q
sudo apt-get install -qy --no-install-recommends clang-20 lld-20 llvm-20 libclang-rt-20-dev \
    libc++-20-dev libc++abi-20-dev uuid-dev device-tree-compiler
for name in xcrun clang clang++ c++; do sudo install -m 755 "$here/apple-compiler" "/usr/bin/$name"; done
for name in ld.lld llvm-objcopy llvm-nm llvm-ar llvm-objdump; do sudo ln -sf "/usr/lib/llvm-20/bin/$name" "/usr/bin/$name"; done
