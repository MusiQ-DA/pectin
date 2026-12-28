#!/usr/bin/env bash
# Update a running Pectin installation over SSH, without taking out the microSD card.
#
# Copies build/output to the uConsole and installs the kernel, the device trees and
# the matching PectinMetal.bundle together. Keeps cmdline.txt and config.txt. The
# replaced files stay on the uConsole, and --rollback puts them back.
#
# Runs on the Mac. The uConsole asks for its administrator password once.

set -euo pipefail

PROG=$(basename "$0")
RUNTIME="build/output"
SSH_CONFIG=""
HOST=""
ACTION="install"

usage() {
    cat <<USAGE
Usage: ./$PROG [--runtime DIR] [--ssh-config FILE] [--rollback] USER@HOST

  --runtime DIR       Build output to install (default: build/output)
  --ssh-config FILE   SSH configuration to use
  --rollback          Put the files back that the last update replaced
  --help              Show this help
USAGE
}
die() { echo "error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --runtime) [[ $# -ge 2 ]] || die "--runtime needs an argument"; RUNTIME=$2; shift 2 ;;
        --ssh-config) [[ $# -ge 2 ]] || die "--ssh-config needs an argument"; SSH_CONFIG=$2; shift 2 ;;
        --rollback) ACTION="rollback"; shift ;;
        --help|-h) usage; exit 0 ;;
        -*) die "unknown option: $1 (try --help)" ;;
        *) [[ -z "$HOST" ]] || die "more than one host given"; HOST=$1; shift ;;
    esac
done
[[ -n "$HOST" ]] || { usage >&2; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
options=(-o ConnectTimeout=10)
[[ -z "$SSH_CONFIG" ]] || options+=(-F "$SSH_CONFIG")

work=$(mktemp -d)
stage=""
cleanup() {
    rm -rf "$work"
    [[ -z "$stage" ]] || ssh "${options[@]}" "$HOST" "rm -rf '$stage'" >/dev/null 2>&1 || true
}
trap cleanup EXIT

if [[ "$ACTION" == install ]]; then
    [[ -f "$RUNTIME/SHA256SUMS" ]] || die "no finished build in $RUNTIME (run ./pectin-prepare build first)"
    echo "==> Checking the build"
    (cd "$RUNTIME" && shasum -a 256 --quiet -c SHA256SUMS) || die "$RUNTIME does not match its SHA256SUMS"
    # The drive keeps its own config.txt.
    grep -v '  BOOT/config\.txt$' "$RUNTIME/SHA256SUMS" > "$work/SHA256SUMS"
    grep -q '  BOOT/kernel_2712\.img$' "$work/SHA256SUMS" || die "the build has no kernel"
    grep -q '  Library/GPUBundles/PectinMetal\.bundle/Contents/MacOS/PectinMetal$' "$work/SHA256SUMS" ||
        die "the build has no PectinMetal.bundle"
fi
cp "$here/apply-update.sh" "$here/../storage/boot/pectin-boot" "$work/"

stage=$(ssh "${options[@]}" "$HOST" 'mktemp -d /var/tmp/pectin-update.XXXXXX')
[[ "$stage" =~ ^/var/tmp/pectin-update\.[A-Za-z0-9]+$ ]] || { stage=""; die "could not create a folder on $HOST"; }
if [[ "$ACTION" == install ]]; then
    echo "==> Copying the build to $HOST"
    cut -c67- "$work/SHA256SUMS" > "$work/files"
    COPYFILE_DISABLE=1 tar -C "$RUNTIME" -cf - -T "$work/files" | ssh "${options[@]}" "$HOST" "tar -xf - -C '$stage'"
    cp "$work/SHA256SUMS" "$work/send"
    scp -q "${options[@]}" "$work/send" "$HOST:$stage/SHA256SUMS"
fi
scp -q "${options[@]}" "$work/apply-update.sh" "$work/pectin-boot" "$HOST:$stage/"

echo "==> Installing (administrator password of the uConsole)"
ssh -t "${options[@]}" "$HOST" "sudo /bin/bash '$stage/apply-update.sh' $ACTION '$stage'"
echo "Done. Restart the uConsole now: until then, apps that start may not find the GPU."
