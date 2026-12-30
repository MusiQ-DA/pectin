#!/bin/bash
# Build the mobile data package for the uConsole: the service for the SIM7600 module, the menu bar app and install.sh.
# Runs on the Mac and needs Xcode.
# Usage: build.sh [OUTPUT]     Result: OUTPUT/package, default build/cellular/package
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
project=$(cd "$here/../../.." && pwd)
output=${1:-$project/build/cellular}
package=$output/package
name=org.pectin.uconsole.cellular
"$project/third_party/macosonipad/build.sh" "$output"
rm -rf "$package"
mkdir -p "$package"
xcrun clang -std=gnu17 -O2 -Wall -Wextra -Werror -target arm64-apple-macosx26.0 \
    -framework CoreFoundation -framework IOKit -framework SystemConfiguration \
    -o "$package/$name" "$here/service.c"
codesign -f -s - --timestamp=none -i "$name" "$package/$name"
cp "$here/$name.plist" "$here/install.sh" "$package/"
ditto "$output/Cellular Data.app" "$package/Cellular Data.app"
echo "Built $package"
