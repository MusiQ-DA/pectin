# Pectin on the ClockworkPi uConsole (CM5)

This fork runs macOS on a uConsole with a Raspberry Pi Compute Module 5. Upstream Pectin does not support the uConsole.
It is experimental, and tested on one uConsole with a CM5 Lite and the older display panel.

| Part | Status |
| --- | --- |
| Display, brightness, keyboard, trackball | Work |
| Speakers, headphone jack, USB audio | Work |
| Battery level, charging, power button | Work |
| Wi-Fi, USB-A port | Work |
| [Deep sleep](../../docs/uconsole.md#sleep) | Works. The power key wakes it. It takes about 1 W and lasts about 21 hours. |
| Start from microSD or NVMe | Works |
| [4G module](#use-the-4g-module) (SIM7600G-H) | Works for data. Roaming and a SIM with a PIN are untested. |
| Newer display panel | Untested |
| Compute Module 4 | Not supported, like in upstream Pectin |

The design, the choices and the open points are in [docs/uconsole.md](../../docs/uconsole.md).

## Install

You need an Apple silicon Mac with Xcode and a microSD card with at least 32 GB. **Preparation erases the whole card.** Read the
[installer guide](../prepare/README.md) first.

```sh
git clone https://github.com/MusiQ-DA/pectin.git
cd pectin
./pectin-prepare
```

Put the card into the uConsole and turn it on. The usual boot order tries the card before the NVMe drive, so a Linux
installation there stays as it is and starts again without the card.

## Update an installation

Neither way needs a new installation: the account, apps and files stay. The kernel and `PectinMetal.bundle` always
change together, because they must come from the same build. Update only to a build for the macOS version that is installed.

With macOS running on the uConsole and Remote Login turned on:

```sh
./tools/uconsole/update-over-ssh.sh USER@HOST
```

Then restart. The replaced files stay on the uConsole, and `--rollback` puts them back. If it does not start any more,
put the microSD card into a Mac and install a working build:

```sh
./tools/uconsole/update-pectin-sd.sh
```

## Stay awake at the login screen

On battery, macOS falls asleep a few minutes after it shows the login screen. To keep it awake for an hour there, copy
`tools/uconsole/login-awake` to the uConsole and run this in the copied folder:

```sh
sudo ./install.sh          # from the next login screen on
sudo ./install.sh remove
```

## Use the 4G module

Build on the Mac with Xcode, then copy `build/cellular/package` to the uConsole and install it there:

```sh
./tools/uconsole/cellular/build.sh       # on the Mac
sudo ./install.sh                        # on the uConsole, in the copied folder
```

Mobile data starts turned off. Open **Cellular Data** from Applications, enter the APN of your provider and turn it on.
The module keeps its APN and USB mode, also for Debian. `sudo ./install.sh remove` removes the service and the app. How it
works and what is untested is in [docs/uconsole.md](../../docs/uconsole.md#mobile-data).

`third_party/macosonipad/follow.sh` shows whether the app has a new revision, and `--update` moves to it.

## Move from the microSD card to the NVMe drive

[move-to-nvme.sh](move-to-nvme.sh) runs on the uConsole, in macOS. It **erases the NVMe drive**, including a Debian or
Ubuntu installation on it, and copies the running macOS there with its account, apps and files. Back up first. The card
stays as it is.

```sh
sudo ./move-to-nvme.sh --check   # shows both drives and changes nothing
sudo ./move-to-nvme.sh           # asks before it erases anything, takes about half an hour
```

Then shut down, take out the card, start, and run `sudo ./move-to-nvme.sh --grow` to use the whole drive. The usual boot
order tries the card first, so the uConsole starts from the NVMe drive once the card is out.

## Dual boot: keep Debian/Ubuntu on the NVMe

Pectin's installer erases the **entire selected drive** and creates its own GPT
layout. It has no boot menu for sharing a disk with Debian/Ubuntu, and the Raspberry Pi
firmware boots one kernel per drive from `config.txt`.

The safest setup on the uConsole is:

- **Debian/Ubuntu stays on the NVMe.** Do not point `pectin-prepare` at the NVMe disk.
- **Pectin runs from a microSD card or a USB SSD.** The uConsole microSD slot
  works with the CM5, and the CM5 firmware can boot from USB. Plug in the
  Pectin medium to run macOS; remove it to boot Debian/Ubuntu from NVMe. If the boot
  order needs changing, use `sudo rpi-eeprom-config` on Debian/Ubuntu to set
  `BOOT_ORDER` so the removable medium is tried before NVMe.

If you do want to reuse the NVMe for Pectin later, take a full backup first
with the script below, because restoring Debian/Ubuntu otherwise means reinstalling it.

## Collect hardware facts while Debian/Ubuntu is running

Before implementing or tuning the uConsole drivers, run the read-only fact
collector on the uConsole:

```sh
./collect-ubuntu-hardware.sh
# optional: active read-only probe of the AXP228 at I2C address 0x34
sudo ./collect-ubuntu-hardware.sh /tmp/uconsole-facts --probe-axp
```

It saves the board/firmware configuration, applied overlays, `dmesg`, AXP and
battery sysfs state, backlight, DSI modes, RP1 clocks, NVMe model/queue
parameters, thermal readings and USB devices into a timestamped directory.
Keep the result with the Debian/Ubuntu backup; it answers several open questions in
[docs/uconsole.md](../../docs/uconsole.md) (panel variant, AXP chip ID and
registers, rail state, current kernel/DKMS setup, NVMe model) without guessing.

## Back up Debian/Ubuntu before touching the NVMe

Run this **on the uConsole while Debian/Ubuntu is running**, with an external USB drive,
SD card or mounted network share attached:

```sh
sudo ./backup-ubuntu.sh /media/$USER/BACKUP
```

The script:

- identifies the whole disk that holds `/` (normally `/dev/nvme0n1`) and refuses
  to write the backup onto that same disk;
- saves partition tables (`sfdisk`, `fdisk`, `parted`, `sgdisk`), `blkid`,
  `fstab`, `/etc` network and boot configuration, the whole `/boot/firmware`
  partition, EEPROM/bootloader configuration, package selections and hardware
  inventory under `metadata/`;
- writes a compressed, byte-exact image of the whole disk to
  `image/disk.img.zst` (or `.img.gz` / `.img`) and checks it afterwards;
- optionally archives `/home` and `/root` with `--include-home`;
- writes `RESTORE.txt` with the exact restore steps.

Useful options:

```sh
# Metadata, /boot/firmware and /etc only, no full disk image
sudo ./backup-ubuntu.sh /media/$USER/BACKUP --config-only --include-home

# Uncompressed image, or gzip if zstd is not installed
sudo ./backup-ubuntu.sh /media/$USER/BACKUP --compression none
sudo ./backup-ubuntu.sh /media/$USER/BACKUP --compression gzip
```

Keep the backup on a separate drive and copy it off the uConsole as well.

## Back up directly to a Mac/external drive over SSH

When the Mac's internal disk is tight, use the Mac-side puller to stream the
compressed NVMe image straight to an external drive:

```sh
UCONSOLE_SUDO_PASSWORD=... ./backup-uconsole-to-mac.sh \
  --host user@uconsole.example \
  --dest "/path/to/external/backup"
```

Use `--config-only` for a quick metadata/facts-only copy. The script uploads the
helper scripts, runs the read-only metadata/facts collection with sudo, streams
`dd | zstd` from the uConsole into the destination, verifies the archive and
writes `RESTORE.txt` and `image/SHA256SUMS`. The uConsole needs key-based SSH
from the Mac; remote sudo can be passwordless or supplied through
`UCONSOLE_SUDO_PASSWORD`.

## Restore Debian/Ubuntu from the backup

If the NVMe is overwritten, boot the uConsole from a microSD card or USB drive
with Raspberry Pi OS, Debian or Ubuntu, mount the drive holding the backup, and run:

```sh
sudo ./restore-ubuntu.sh /media/$USER/BACKUP/uconsole-backup-YYYYMMDD-HHMMSS /dev/nvme0n1
```

The script verifies the image checksum, checks the target is a whole disk of at
least the original size, refuses to write to the disk it booted from, asks you
to type the target device path, writes the image back and re-reads the
partition table. `--verify` reads the disk back and compares hashes. The CM5
bootloader lives in the module's EEPROM/SPI, not on the disk, so if you changed
`BOOT_ORDER` or other EEPROM settings, restore them from
`metadata/eeprom-config.txt`.

## Building Pectin here

```sh
./pectin-prepare build
```

See [docs/runtime.md](../../docs/runtime.md) for what it needs.
