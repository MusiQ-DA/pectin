#!/bin/bash
# Build the menu bar app for mobile data from the pinned revision. Needs Xcode.
# Usage: build.sh [OUTPUT]     Result: "OUTPUT/Cellular Data.app", ad hoc signed
#        build.sh --check      Only compare the app's interface with interface.txt. Needs no Mac.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
project=$(cd "$here/../.." && pwd)
source "$here/source.sh"
check=false
if [[ ${1:-} == --check ]]; then check=true; shift; fi
output=${1:-$project/build/cellular}
mkdir -p "$output" "$project/build"
output=$(cd "$output" && pwd)
tree=$(mktemp -d "$project/build/.cellular.XXXXXX")
trap 'rm -rf "$tree"' EXIT
git init -q "$tree/git"
git -C "$tree/git" fetch -q --depth 1 "$REPOSITORY" "$REVISION"
test "$(git -C "$tree/git" rev-parse FETCH_HEAD)" = "$REVISION"
git -C "$tree/git" archive FETCH_HEAD "${USED[@]}" | tar -x -C "$tree"
python3 "$here/interface.py" "$tree/source/shims/CellularControl" | diff -u "$here/interface.txt" - ||
    { echo "The app's interface changed. Adapt the modem service, then update interface.txt." >&2; exit 1; }
if $check; then exit; fi
bash "$tree/source/shims/CellularControl/build.sh" "$output"
codesign --verify --strict --deep "$output/Cellular Data.app"
cp "$tree/LICENSE" "$output/Cellular Data.app/Contents/Resources/LICENSE"
codesign -f -s - --timestamp=none "$output/Cellular Data.app"
codesign --verify --strict --deep "$output/Cellular Data.app"
