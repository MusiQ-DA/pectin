#!/bin/bash
# The part of update-over-ssh.sh that runs on the uConsole, as root.
# Usage: apply-update.sh {install|rollback} STAGE
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin

action=$1
stage=$2
saved=/private/var/db/pectin-previous
bundle=/Library/GPUBundles/PectinMetal.bundle
# macOS keeps this folder on the Data volume. See tools/prepare/install.sh.
driver=/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PectinMetal.bundle/Contents/MacOS/PectinMetal

fail() { echo "error: $*" >&2; exit 1; }
[[ $EUID == 0 ]] || fail "needs root"
[[ $action == install || $action == rollback ]] || fail "unknown action"

boot=""
unmount_boot() {
    cd /
    [[ -z $boot ]] || /bin/bash "$stage/pectin-boot" unmount >/dev/null ||
        echo "warning: BOOT is still mounted. Unmount it before restarting." >&2
}
trap unmount_boot EXIT

mount_boot() {
    local report
    report=$(/bin/bash "$stage/pectin-boot" mount) || fail "could not mount BOOT"
    boot=$(sed -n 's/^Mounted at \(.*\) (writable: true)$/\1/p' <<<"$report")
    [[ -n $boot && -f $boot/kernel_2712.img ]] || fail "unexpected BOOT volume"
    grep -q 'root=PARTUUID=' "$boot/cmdline.txt" || fail "BOOT/cmdline.txt names no root partition"
}

# Copies $1 next to $2, checks it and only then replaces $2.
replace() {
    local new=$2.new
    mkdir -p "$(dirname "$2")"
    cp -X "$1" "$new"
    cmp -s "$1" "$new" || { rm -f "$new"; fail "could not write $2"; }
    mv -f "$new" "$2"
}

# $1: a folder with BOOT/ and PectinMetal.bundle, whose binary is a real file.
put() {
    local from=$1 file
    echo "==> Graphics driver"
    replace "$from/PectinMetal.bundle/Contents/MacOS/PectinMetal" "$driver"
    for file in Info.plist Resources/THIRD_PARTY_NOTICES.txt _CodeSignature/CodeResources; do
        replace "$from/PectinMetal.bundle/Contents/$file" "$bundle/Contents/$file"
    done
    mkdir -p "$bundle/Contents/MacOS"
    ln -sfn "$driver" "$bundle/Contents/MacOS/PectinMetal"
    chown -R 0:0 "$bundle" "${driver%/Contents/*}"
    chmod -R u+rwX,go+rX,go-w "$bundle" "${driver%/Contents/*}"
    # Without this the built-in panel stays on the startup logo. See "Framebuffer format" in docs/runtime.md.
    # Earlier versions ignore it, so a rollback keeps it.
    defaults write /Library/Preferences/com.apple.WindowServer CAEnableDeepFramebuffer -bool false
    chmod 644 /Library/Preferences/com.apple.WindowServer.plist
    echo "==> BOOT"
    # The kernel comes last: with an old one, the uConsole still starts.
    while IFS= read -r file; do
        [[ $file == kernel_2712.img ]] || replace "$from/BOOT/$file" "$boot/$file"
    done < <(cd "$from/BOOT" && find . -type f | sed 's|^\./||')
    replace "$from/BOOT/kernel_2712.img" "$boot/kernel_2712.img"
    sync
}

if [[ $action == install ]]; then
    cd "$stage"
    shasum -a 256 --quiet -c SHA256SUMS || fail "the copied files are damaged"
    mount_boot
    mkdir -p "$stage/new"
    mv "$stage/BOOT" "$stage/new/BOOT"
    mv "$stage/Library/GPUBundles/PectinMetal.bundle" "$stage/new/PectinMetal.bundle"

    echo "==> Saving the installed files"
    rm -rf "$saved.new"
    mkdir -p "$saved.new/BOOT"
    ditto "$bundle" "$saved.new/PectinMetal.bundle"
    binary=$saved.new/PectinMetal.bundle/Contents/MacOS/PectinMetal
    if [[ -L $binary ]]; then rm "$binary"; cp -X "$bundle/Contents/MacOS/PectinMetal" "$binary"; fi
    while IFS= read -r file; do
        [[ -f $boot/$file ]] || continue
        mkdir -p "$(dirname "$saved.new/BOOT/$file")"
        cp -X "$boot/$file" "$saved.new/BOOT/$file"
    done < <(cd "$stage/new/BOOT" && find . -type f | sed 's|^\./||')
    [[ -s $saved.new/BOOT/kernel_2712.img && -s $binary ]] || fail "could not save the installed files"
    rm -rf "$saved"
    mv "$saved.new" "$saved"

    put "$stage/new"
else
    [[ -s $saved/BOOT/kernel_2712.img && -s $saved/PectinMetal.bundle/Contents/MacOS/PectinMetal ]] ||
        fail "there is no earlier version to go back to"
    mount_boot
    put "$saved"
fi
unmount_boot
boot=""
trap - EXIT
echo "==> Installed"
