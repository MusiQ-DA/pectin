# ClockworkPi uConsole (CM5) notes and Debian/Ubuntu backup tools

This fork is a place to prepare **Pectin on the ClockworkPi uConsole with a
Raspberry Pi Compute Module 5**. Upstream Pectin does not support the uConsole
yet. This directory contains the safety tools for the Debian/Ubuntu NVMe installation
that is currently on the device, plus the findings from investigating the port.

## Status of uConsole support

Upstream `Cosmo/pectin` supports Raspberry Pi 5, Compute Module 5 on the CM5 IO
Board and Raspberry Pi 500/500+. The uConsole uses a CM5, but its carrier board
adds hardware that Pectin does not drive:

| uConsole part | Linux description | Pectin today |
| --- | --- | --- |
| Internal display | 5.0" 720x1280 JD9365 / `cwu50` panel, rotated 90°, 4-lane MIPI DSI on RP1 DSI1, burst video mode; reset on RP1 GPIO8; OCP8178 backlight on RP1 GPIO9 | **No driver.** Pectin's display driver only drives the BCM2712 HDMI outputs. There is no RP1 DSI host/panel driver. |
| AXP228 PMIC | Bit-banged I²C on RP1 GPIO0 (SDA) / GPIO1 (SCL), IRQ on GPIO2. Regulators, battery gauge, ADC, power button | **No driver.** Rails come up from the PMIC defaults, so the board may boot, but battery status, charging and clean power-off are missing. |
| Audio | RP1 I²S on GPIO12/13, AW8110 speaker amp (PA_EN GPIO11, HP_DET GPIO10), headphone jack | **No driver.** Pectin currently has HDMI audio only. |
| Keyboard, trackball | USB HID devices behind the onboard MCU | Expected to work with Pectin's Apple USB driver; needs testing. |
| Wi-Fi / Bluetooth | CM5 wireless module (CYW43455), if fitted | Pectin already drives CYW43455 on the Pi 5; needs testing on the CM5. |
| NVMe | PCIe x1 on the uConsole CM5 adapter | Pectin's NVMe driver works with controllers that accept 4 KiB memory pages. |

Reference Linux support lives in
[yota9/uconsole-cm5](https://github.com/yota9/uconsole-cm5) (device-tree
overlays and DKMS drivers for a stock Raspberry Pi kernel), derived from
ClockworkPi's and ak-rex's kernel trees.

The AXP228 and DSI display implementation design is in
[docs/uconsole.md](../../docs/uconsole.md). The display is the main blocker: Pectin would need an RP1 DSI transmitter
driver, the `cwu50` panel initialisation sequence and backlight control, plus
integration into the macOS display path. The AXP228 and audio drivers are
smaller, independent pieces. Do not expect a ready image until those exist and
have been tested on real hardware.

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

The stock Pectin runtime for Pi 5 / CM5 / 500+ can be built on an Apple silicon
Mac with:

```sh
./pectin-prepare build --ipsw ~/Downloads/UniversalMac_27.2.1_26B131_Restore.ipsw
```

It needs Xcode, Homebrew tools (`aarch64-elf-gcc` and `aarch64-elf-binutils`
are currently missing on this machine; the installer offers to install them),
about 100 GB of free space and the macOS 27.2.1 (26B131) IPSW. That produces the
upstream CM5 runtime, which does not yet drive the uConsole panel. uConsole
support has to be implemented in `drivers/display`, `drivers/power` and
`drivers/audio` and tested on the device.
