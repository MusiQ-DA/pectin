#!/bin/bash
# Install or remove mobile data on the uConsole. Runs there, in macOS, from the folder that build.sh made.
# Usage: sudo ./install.sh [remove]
# Mobile data starts turned off. remove keeps the APN settings and the network service.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
name=org.pectin.uconsole.cellular
program=/Library/PrivilegedHelperTools/$name
job=/Library/LaunchDaemons/$name.plist
app="/Applications/Cellular Data.app"
[[ $EUID == 0 ]] || { echo "Run this with sudo." >&2; exit 1; }
[[ ${1:-} == "" || ${1:-} == remove ]] || { echo "Usage: sudo $0 [remove]" >&2; exit 1; }
if [[ ${1:-} == "" ]]; then
    codesign --verify --strict "$here/$name"
    codesign --verify --strict --deep "$here/Cellular Data.app"
fi
if launchctl print "system/$name" >/dev/null 2>&1; then
    launchctl bootout "system/$name" 2>/dev/null || true   # turns the module off first
    for _ in {1..30}; do launchctl print "system/$name" >/dev/null 2>&1 || break; sleep 1; done
fi
rm -f "$program" "$job"
rm -rf "$app"
if [[ ${1:-} == remove ]]; then
    echo "Removed. The module keeps its USB mode and APN."
    exit
fi
install -d -o root -g wheel -m 755 /Library/PrivilegedHelperTools
install -o root -g wheel -m 755 "$here/$name" "$program"
install -o root -g wheel -m 644 "$here/$name.plist" "$job"
ditto "$here/Cellular Data.app" "$app"
chown -R root:wheel "$app"
launchctl bootstrap system "$job"
echo "Installed. Open Cellular Data from Applications to turn mobile data on."
