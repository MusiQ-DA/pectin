#!/bin/bash
# Keep the uConsole awake for an hour at the login screen, also on battery. Runs there, in macOS.
# Usage: sudo ./install.sh [remove]
# It takes effect when the login screen appears next.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
name=org.pectin.uconsole.login-awake
job=/Library/LaunchAgents/$name.plist
[[ $EUID == 0 ]] || { echo "Run this with sudo." >&2; exit 1; }
[[ ${1:-} == "" || ${1:-} == remove ]] || { echo "Usage: sudo $0 [remove]" >&2; exit 1; }
if [[ ${1:-} == remove ]]; then
    rm -f "$job"
    echo "Removed."
    exit
fi
install -o root -g wheel -m 644 "$here/$name.plist" "$job"
echo "Installed."
