#!/bin/bash
# Prepare Ubuntu 24.04 for check.sh and for building the kernel image: LLVM, a cross compiler, QEMU,
# and stand-ins for Apple's commands.
# Changes /usr/bin, so use it only on a machine that is thrown away. Usage: linux.sh     (needs root or sudo)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if (( EUID )); then exec sudo "$here/linux.sh"; fi
export DEBIAN_FRONTEND=noninteractive
llvm=23 # as on the Mac
install() { apt-get install -qy --no-install-recommends "$@"; }
apt-get update -q
install ca-certificates curl
curl -fsSL --proto '=https' --retry 5 --retry-all-errors --connect-timeout 20 https://apt.llvm.org/llvm-snapshot.gpg.key -o /etc/apt/trusted.gpg.d/llvm.asc
echo "deb http://apt.llvm.org/noble/ llvm-toolchain-noble-$llvm main" > /etc/apt/sources.list.d/llvm.list
apt-get update -q
install "clang-$llvm" "lld-$llvm" "llvm-$llvm" "libclang-rt-$llvm-dev" "libc++-$llvm-dev" "libc++abi-$llvm-dev" \
    gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu bison flex gcc git liblzfse1 libssl-dev make patch perl \
    python3 qemu-system-arm sudo uuid-dev xz-utils
# Ubuntu's device tree compiler is too old for some of Raspberry Pi's overlays. Static, because QEMU brings the old library.
dtc=$(mktemp -d)
curl -fsSL --proto '=https' --retry 5 --retry-all-errors --connect-timeout 20 https://mirrors.edge.kernel.org/pub/software/utils/dtc/dtc-1.8.1.tar.xz -o "$dtc/dtc.tar.xz"
echo "23526015a6f1550e0541a53fe7acea1b5a11e3697cdf3a3bdc076abc38f6045d  $dtc/dtc.tar.xz" | sha256sum --quiet -c
tar -xf "$dtc/dtc.tar.xz" --strip-components 1 -C "$dtc"
make -s -C "$dtc" STATIC_BUILD=1 NO_PYTHON=1 NO_YAML=1 NO_VALGRIND=1 PREFIX=/usr/local install-bin
rm -rf "$dtc"
for name in xcrun cc clang clang++ c++; do command install -m 755 "$here/apple-compiler" "/usr/bin/$name"; done
for name in plutil codesign; do command install -m 755 "$here/apple-tools" "/usr/bin/$name"; done
for name in ld.lld llvm-objcopy llvm-nm llvm-ar llvm-objdump; do ln -sf "/usr/lib/llvm-$llvm/bin/$name" "/usr/bin/$name"; done
ln -sfn "/usr/lib/llvm-$llvm" /usr/lib/llvm-apple
# Ubuntu has no compiler for bare metal.
command install -m 755 "$here/bare-metal-gcc" /usr/bin/aarch64-elf-gcc
for name in ld ar nm objcopy objdump; do ln -sf "aarch64-linux-gnu-$name" "/usr/bin/aarch64-elf-$name"; done
ln -sf make /usr/bin/gmake
rm -rf /usr/local/include/apple
cp -R "$here/include" /usr/local/include/apple
