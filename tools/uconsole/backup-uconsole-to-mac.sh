#!/usr/bin/env bash
# Pull a Debian/Ubuntu backup of the uConsole NVMe from the Mac over SSH.
#
# Run this ON THE MAC (or any host that can reach the uConsole and has the
# destination drive mounted). The disk image is compressed on the uConsole and
# streamed directly into DEST; no large temporary copy is written to the Mac's
# internal disk.
#

#
# The uConsole needs key-based SSH access from this host (BatchMode) and the
# remote user needs sudo. If sudo is not passwordless, set
# UCONSOLE_SUDO_PASSWORD or enter it interactively.

set -Eeuo pipefail

PROG=$(basename "$0")
STAMP=$(date +%Y%m%d-%H%M%S)
HOST=""
DEST=""
DEVICE="/dev/nvme0n1"
CONFIG_ONLY=0
INCLUDE_HOME=0
COMPRESSION="zstd"
SKIP_VERIFY=0
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)

usage() {
    cat <<EOF
Usage: ./$PROG --dest DIR [options]

Pull a backup of the uConsole boot disk over SSH into DIR on this Mac.

Options:
  --host USER@HOST     SSH target for the uConsole (required)
  --dest DIR           Destination directory (must be writable; use an external drive)
  --device DEV         Remote whole-disk device (default: $DEVICE)
  --config-only        Skip the full disk image; copy metadata/config only
  --include-home       Also archive /home and /root in the metadata
  --compression C      zstd (default), gzip or none (compressed on the uConsole)
  --skip-verify        Skip testing the compressed image after transfer
  --help               Show this help

Environment:
  UCONSOLE_SUDO_PASSWORD   Password for remote sudo (if not passwordless)
EOF
}

die() { echo "error: $*" >&2; exit 1; }
info() { echo "==> $*"; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --host) [[ $# -ge 2 ]] || die "--host needs an argument"; HOST=$2; shift 2 ;;
        --dest) [[ $# -ge 2 ]] || die "--dest needs an argument"; DEST=$2; shift 2 ;;
        --device) [[ $# -ge 2 ]] || die "--device needs an argument"; DEVICE=$2; shift 2 ;;
        --config-only) CONFIG_ONLY=1; shift ;;
        --include-home) INCLUDE_HOME=1; shift ;;
        --compression) [[ $# -ge 2 ]] || die "--compression needs an argument"; COMPRESSION=$2; shift 2 ;;
        --skip-verify) SKIP_VERIFY=1; shift ;;
        --help|-h) usage; exit 0 ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[[ -n "$DEST" ]] || { usage >&2; exit 2; }
[[ -n "$HOST" ]] || die "--host is required"
[[ -d "$DEST" ]] || die "destination directory does not exist: $DEST (mount the destination drive first)"
[[ -w "$DEST" ]] || die "destination is not writable: $DEST"
case "$COMPRESSION" in zstd|gzip|none) ;; *) die "--compression must be zstd, gzip or none" ;; esac

command -v ssh >/dev/null || die "ssh not found"
command -v tar >/dev/null || die "tar not found"
command -v shasum >/dev/null || die "shasum not found"
if [[ $CONFIG_ONLY -eq 0 ]]; then
    case "$COMPRESSION" in
        zstd) command -v zstd >/dev/null || die "zstd not found on this Mac (brew install zstd)" ;;
        gzip) command -v gzip >/dev/null || die "gzip not found" ;;
        none) ;;
    esac
fi

SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=10 -o StrictHostKeyChecking=accept-new)

info "Checking SSH access to $HOST"
ssh "${SSH_OPTS[@]}" "$HOST" 'echo connected: $(hostname)' || die "cannot SSH to $HOST with key auth"

# Remote sudo setup
SUDO_PASS=${UCONSOLE_SUDO_PASSWORD:-}
if ! ssh "${SSH_OPTS[@]}" "$HOST" 'sudo -n true 2>/dev/null'; then
    if [[ -z "$SUDO_PASS" ]]; then
        if [[ -t 0 ]]; then
            read -r -s -p "sudo password for $HOST: " SUDO_PASS; echo
        else
            die "remote sudo needs a password; set UCONSOLE_SUDO_PASSWORD"
        fi
    fi
fi

# Run a command remotely as root, passing stdout/stderr through.
remote_sudo() {
    local cmd=$1
    if [[ -n "$SUDO_PASS" ]]; then
        printf '%s\n' "$SUDO_PASS" | ssh -T "${SSH_OPTS[@]}" "$HOST" \
            "sudo -S -p '' bash -c $(printf '%q' "$cmd")"
    else
        ssh -T "${SSH_OPTS[@]}" "$HOST" \
            "sudo -n bash -c $(printf '%q' "$cmd")"
    fi
}

pull_remote_dir() {
    local remote_parent=$1 remote_name=$2 local_dir=$3
    mkdir -p "$local_dir"
    remote_sudo "tar -C $(printf '%q' "$remote_parent") -cf - $(printf '%q' "$remote_name")" \
        | tar -C "$local_dir" --strip-components=1 -xf -
}

avail_kb=$(df -Pk "$DEST" | awk 'NR==2 {print $4}')
if [[ $CONFIG_ONLY -eq 0 && "$avail_kb" -lt $((10 * 1024 * 1024)) ]]; then
    die "less than 10 GiB free on $DEST ($((avail_kb / 1024 / 1024)) GiB)"
fi

BACKUP_DIR="$DEST/uconsole-backup-$STAMP"
mkdir -p "$BACKUP_DIR/metadata" "$BACKUP_DIR/image"
echo "Backup directory: $BACKUP_DIR"

# Upload helper scripts to the uConsole
info "Uploading backup scripts to $HOST"
ssh "${SSH_OPTS[@]}" "$HOST" 'cat > /tmp/backup-ubuntu.sh && chmod +x /tmp/backup-ubuntu.sh' < "$SCRIPT_DIR/backup-ubuntu.sh"
ssh "${SSH_OPTS[@]}" "$HOST" 'cat > /tmp/collect-ubuntu-hardware.sh && chmod +x /tmp/collect-ubuntu-hardware.sh' < "$SCRIPT_DIR/collect-ubuntu-hardware.sh"

REMOTE_WORK=/var/tmp
info "Collecting metadata and configuration on the uConsole"
extra_args="--config-only"
[[ $INCLUDE_HOME -eq 1 ]] && extra_args="$extra_args --include-home"
meta_out=$(remote_sudo "/tmp/backup-ubuntu.sh $REMOTE_WORK $extra_args")
printf '%s\n' "$meta_out"
meta_remote=$(printf '%s\n' "$meta_out" | tr -d '\r' | sed -n 's/^Backup finished: //p' | tail -n 1)
if [[ -z "$meta_remote" ]]; then
    meta_remote=$(remote_sudo "ls -dt $REMOTE_WORK/uconsole-backup-* 2>/dev/null | head -n 1" | tr -d '\r')
fi
[[ -n "$meta_remote" ]] || die "could not locate remote metadata directory"
remote_sudo "test -d $(printf '%q' "$meta_remote")" || die "remote metadata directory missing: $meta_remote"

info "Collecting current hardware facts"
facts_out=$(remote_sudo "/tmp/collect-ubuntu-hardware.sh $REMOTE_WORK")
printf '%s\n' "$facts_out"
facts_remote=$(printf '%s\n' "$facts_out" | tr -d '\r' | sed -n 's/^Done: //p' | tail -n 1)
if [[ -z "$facts_remote" ]]; then
    facts_remote=$(remote_sudo "ls -dt $REMOTE_WORK/uconsole-facts-* 2>/dev/null | head -n 1" | tr -d '\r')
fi
[[ -n "$facts_remote" ]] || die "could not locate remote facts directory"
remote_sudo "test -d $(printf '%q' "$facts_remote")" || die "remote facts directory missing: $facts_remote"

info "Pulling metadata and facts"
pull_remote_dir "$REMOTE_WORK" "$(basename "$meta_remote")" "$BACKUP_DIR"
pull_remote_dir "$REMOTE_WORK" "$(basename "$facts_remote")" "$BACKUP_DIR/metadata/facts"

IMAGE_REL=""
if [[ $CONFIG_ONLY -eq 0 ]]; then
    case "$COMPRESSION" in
        zstd) IMAGE_NAME="disk.img.zst" ;;
        gzip) IMAGE_NAME="disk.img.gz" ;;
        none) IMAGE_NAME="disk.img" ;;
    esac
    IMAGE_REL="image/$IMAGE_NAME"
    IMAGE="$BACKUP_DIR/$IMAGE_REL"
    PARTIAL="$IMAGE.part"
    info "Streaming compressed disk image from $DEVICE to $IMAGE"
    case "$COMPRESSION" in
        zstd) remote_pipeline="set -o pipefail; dd if=$DEVICE bs=4M iflag=fullblock status=progress | zstd -T0 -3 -q -c" ;;
        gzip) remote_pipeline="set -o pipefail; dd if=$DEVICE bs=4M iflag=fullblock status=progress | gzip -1 -c" ;;
        none) remote_pipeline="dd if=$DEVICE bs=4M iflag=fullblock status=progress" ;;
    esac
    if ! remote_sudo "$remote_pipeline" > "$PARTIAL" 2> "$BACKUP_DIR/image/transfer.log"; then
        rm -f "$PARTIAL"
        echo "--- transfer log tail ---" >&2
        tail -n 20 "$BACKUP_DIR/image/transfer.log" >&2 || true
        die "disk image transfer failed"
    fi
    mv "$PARTIAL" "$IMAGE"
    if [[ $SKIP_VERIFY -eq 0 ]]; then
        info "Verifying compressed image"
        case "$COMPRESSION" in
            zstd) zstd -t -q "$IMAGE" ;;
            gzip) gzip -t "$IMAGE" ;;
            none) ;;
        esac
    fi
    ( cd "$BACKUP_DIR" && shasum_out=$(shasum -a 256 "$IMAGE_REL") && printf '%s\n' "$shasum_out" > image/SHA256SUMS )
fi

# Restore instructions
cat > "$BACKUP_DIR/RESTORE.txt" <<EOF
uConsole Debian/Ubuntu backup
Created: $(date -u "+%Y-%m-%dT%H:%M:%SZ")
Host: $HOST
Device: $DEVICE
Compression: $COMPRESSION
Backup directory: $BACKUP_DIR

Contents:
  metadata/            backup-info, partition tables, blkid, fstab, /boot/firmware,
                       EEPROM config, package lists, hardware facts (metadata/facts/)
  ${IMAGE_REL:-image/  (no disk image: --config-only backup)}

To restore the full disk image:
  1. Boot the uConsole from a microSD card or USB drive running Debian/Ubuntu
     or Raspberry Pi OS (do NOT boot from the NVMe disk being restored).
  2. Copy the backup directory to the live system (or mount the drive holding it).
  3. Identify the NVMe whole-disk device, normally /dev/nvme0n1:
       lsblk -o NAME,SIZE,TYPE,MODEL
  4. Run the restore script from the pectin checkout:
       sudo ./restore-ubuntu.sh "$BACKUP_DIR" /dev/nvme0n1
  5. If you changed BOOT_ORDER or other EEPROM settings, restore them from
     metadata/eeprom-config.txt using rpi-eeprom-config.
  6. Remove the live microSD/USB drive and reboot into Debian/Ubuntu.

For a --config-only backup there is no disk image; use metadata/ and
metadata/home-and-etc.tar.gz to reinstall and copy files back.
EOF

info "Cleaning up remote temporary files"
remote_sudo "rm -rf -- $(printf '%q' "$meta_remote") $(printf '%q' "$facts_remote") /tmp/backup-ubuntu.sh /tmp/collect-ubuntu-hardware.sh" >/dev/null 2>&1 || true

echo
echo "Backup finished: $BACKUP_DIR"
du -sh "$BACKUP_DIR" 2>/dev/null || true
