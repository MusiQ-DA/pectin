#!/bin/bash
# Build the kernel image and the startup code in a Linux container, without a Mac.
# Usage: build.sh IPSW PLUGIN OUTPUT     (run on any computer with Docker)
#
# IPSW    Apple's UniversalMac_27.2.1_26B131_Restore.ipsw
# PLUGIN  a finished PectinMetal.bundle, from a Mac build or from /Library/GPUBundles of an installed Pectin.
#         It can only be built on a Mac. The image accepts exactly this one.
# OUTPUT  gets BOOT, Library with the plug-in, and SHA256SUMS
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
ipsw=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
plugin=$(cd "$2" && pwd)
mkdir -p "$3"
output=$(cd "$3" && pwd)
[[ -z $(ls -A "$output") ]] || { echo "Expected an empty folder: $output" >&2; exit 1; }

docker build -q -t pectin-linux -f "$root/tools/uconsole/linux/Dockerfile" "$root/tools/uconsole/ci" > /dev/null
# The sources go in as a copy, so nothing in the checkout changes. Downloads stay in a volume.
(cd "$root" && git ls-files -z | COPYFILE_DISABLE=1 tar --null -T - -cf -) |
    docker run --rm -i -v "$ipsw:/ipsw:ro" -v "$plugin:/plugin:ro" -v "$output:/output" -v pectin-inputs:/inputs \
        pectin-linux bash -c 'tar -xf - && bash tools/uconsole/linux/inside.sh'
