#!/bin/bash
# The part of build.sh that runs in the container, in a copy of the sources.
set -euo pipefail
export PECTIN_INPUTS=/inputs PECTIN_OUTPUT=$PWD/build/output PECTIN_SETUP=1
bundle=$PECTIN_OUTPUT/Library/GPUBundles/PectinMetal.bundle
step() {
    echo "$1"
    "${@:2}" > /tmp/log 2>&1 || { tail -40 /tmp/log; exit 1; }
}
mkdir -p "$(dirname "$bundle")"
cp -R /plugin "$bundle"
step "Fetching Raspberry Pi's files" python3 -B tools/uconsole/linux/inputs.py firmware /inputs
step "Reading Apple's kernel from the IPSW" python3 -B tools/uconsole/linux/inputs.py apple /inputs /ipsw
step "Compiling the startup code" bash third_party/tf-a/build.sh
step "Building the kernel image" python3 -B kernel/build.py
step "Checking the result" python3 -B tests/runtime.py
cp -R "$PECTIN_OUTPUT/BOOT" "$PECTIN_OUTPUT/Library" "$PECTIN_OUTPUT/SHA256SUMS" /output/
(cd /output && sha256sum --quiet -c SHA256SUMS)
echo "Built the kernel image"
