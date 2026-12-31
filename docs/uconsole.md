# Pectin on the ClockworkPi uConsole (CM5): AXP228 and DSI display design

This document designs the first two hardware pieces needed to run Pectin on a
ClockworkPi uConsole with a Raspberry Pi Compute Module 5: the AXP228 PMIC and
the internal 5.0" MIPI DSI panel. It describes the hardware, how the drivers fit
Pectin's existing boot and display architecture, the code layout, the test
plan and the open questions that must be answered on hardware before coding.

Related notes and the Ubuntu backup/restore tools live in
[tools/uconsole/README.md](../tools/uconsole/README.md).

## Goals and constraints

- **One universal kernel.** The same `kernel_2712.img` boots on Pi 5, CM5 IO
  Board, Pi 500/500+ and uConsole. uConsole support is selected at runtime, not
  by a separate build or a board-specific disk.
- **No Linux drivers and no Linux device-tree overlays required.** Linux on the
  uConsole uses `yota9/uconsole-cm5`'s overlays and DKMS modules. Pectin owns
  the hardware directly, so the overlays are a reference for register values
  and sequencing, not a runtime dependency.
- **Keep the reference board working.** Every change must be a no-op when the
  AXP228 probe fails. Pectin's Pi 5/CM5/500+ paths, HDMI, HVS and V3D direct
  scanout stay unchanged.
- **Kext size budget.** `kernel/interfaces/build.py` places the driver suite in
  fixed windows: RX (code) 582 KiB, RO 161 KiB, RW 69 KiB. New code and static
  tables must be measured against the current headroom; prefer pure,
  host-testable headers with small IOKit/Mmio adapters.
- **Independent implementation.** The Linux RP1 DSI, RP1 clock, pinctrl,
  `cwu50` panel, `ocp8178` backlight and AXP20x drivers are GPL-2.0. They are
  used as register and sequence references only. Do not copy code. Record the
  references and any adapted register tables in `ACKNOWLEDGMENTS.md`, as
  required by `AGENTS.md`.
- **Discover at runtime.** Probe the AXP228; do not add a board-specific
  `config.txt` or overlay requirement. A boot argument `pectin_uconsole=0`
  disables the probe as an escape hatch.

## Hardware map

All RP1 blocks are relative to `rp1::base()` (BAR1, mapped by
`platform/bcm2712/rp1.cpp`). RP1 GPIO banks have 28/6/20 pins in bank 0/1/2;
the uConsole uses bank 0 pins only.

| Function | Connection | RP1 block / register |
| --- | --- | --- |
| AXP228 I²C SDA | RP1 GPIO0 | GPIO ctrl `0xd0000 + 8*n + 4`, RIO `0xe0000`, PADS `0xf0000 + 4 + 4*n` |
| AXP228 I²C SCL | RP1 GPIO1 | same, n = 1 |
| AXP228 IRQ | RP1 GPIO2 (level low) | GPIO bank 0, input |
| Panel reset / panel ID | RP1 GPIO8 (active low reset) | GPIO bank 0 |
| Backlight OCP8178 | RP1 GPIO9 (1-wire EasyScale) | GPIO bank 0 |
| Headphone detect | RP1 GPIO10 | GPIO bank 0 |
| Speaker amp enable | RP1 GPIO11 | GPIO bank 0 |
| Speakers and headphone jack | RP1 GPIO12/13 | RP1 audio output (PWM) |
| Panel DSI | RP1 DSI1 (4 lanes, 720×1280) | DMA `0x130000`, DSI host `0x134000`, MIPI CFG `0x138000` |
| DSI clocks | RP1 clock manager | `0x18000`: MIPI1_CFG ctrl `0xd4`/div `0xd8`/sel `0xe0`; MIPI1_DPI ctrl `0x4030`/div_int `0x4034`/div_frac `0x4038`/sel `0x403c` |
| DSI interrupt | RP1 MIPI1 (MSI) | route through `drivers/gpio/rp1_msi` mechanism |

Reference RP1 register layout verified against `raspberrypi/linux`
`arch/arm64/boot/dts/broadcom/rp1.dtsi`, `drivers/pinctrl/pinctrl-rp1.c` and
`drivers/clk/clk-rp1.c`. Note that `header::Controller` already maps bank 0
GPIO (`0xd0000`/`0xe0000`/`0xf0000`), the RP1 clock manager (`0x18000`) and
I²C/SPI blocks; the uConsole drivers can map their own views of the same
registers, but must not remux pins the header controller owns, and vice versa.

### Verified on a uConsole

Collected read-only from a running Debian 13 (trixie) ClockworkPi image
(`7.1.4-v8+`, 4 KiB pages) on a CM5 Lite Rev 1.0:

- **Board/firmware:** CM5 Lite Rev 1.0; firmware from 2026-05; EEPROM
  `BOOT_ORDER=0xf461` (SD → NVMe → USB → restart), `POWER_OFF_ON_HALT=1`,
  `BOOT_UART=1` on the reference image.
- **AXP228:** Linux reports `AXP20x variant AXP223 found` (AXP228 is
  register-compatible). It is on the bit-banged bus at address `0x34`
  (RP1 GPIO0/1, Linux `i2c-3`); the IRQ is RP1 GPIO2 and the PEK input is
  functional (`axp20x-pek-dbf`/`dbr`). Battery: 6,700,000 µAh / 24.79 Wh,
  max 4.2 V, min 2.9 V, constant charge current 1.95 A, max 2.1 A (battery
  present and charging on the reference unit). The Linux overlay also muxes
  GPIO2/3 as RP1 I2C1 while using GPIO2 for the AXP IRQ; Pectin should reserve
  GPIO2 and GPIO3 (and drive GPIO2 as a GPIO input for the IRQ, not I2C1).
- **Panel:** **old panel variant** (`Detected old panel type`, reset GPIO8
  driven active-low by the panel driver). DSI connector mode `720x1280`;
  overlay `rotation = <90>`; Linux `fbcon=rotate:1`.
- **DSI clocks actually used:** `clk_mipi1_cfg` 50 MHz (not 25 MHz),
  `clk_mipi1_dsi_byteclk` 45,833,333 Hz, `clk_mipi1_dpi` 61,111,240 Hz from
  PLL_SYS 200 MHz. The overlay's `assigned-clock-rates` are exactly
  45,833,333 / 61,111,240; use these verified values.
- **Backlight:** max brightness 9, default 5; control on RP1 GPIO9, active high.
- **GPIO ownership observed:** GPIO0/1 I²C, GPIO2 AXP IRQ, GPIO8 reset,
  GPIO9 backlight; GPIO10/11 are unclaimed in Linux (audio on this image uses
  USB audio devices plus `rp1_aout`/`googlevoicehat-soundcard`; the speakers are
  wired to `rp1_aout`, see [Built-in audio](#built-in-audio)).
- **Wi-Fi:** BCM4345/6 (CYW43455) via `brcmfmac`, so Pectin's CYW43455 path is
  the right target.
- **NVMe:** tested with a Micron 2450 256 GB (MTFDKBA256TFK), 512 B logical
  blocks, which works with a 4 KiB-page Linux kernel and therefore satisfies
  Pectin's 4 KiB-page NVMe requirement. Reference layout: p1 512 MiB
  `/boot/firmware`, p2 ext4 root. Linux sets `nvme.max_host_mem_size_mb=32`
  while the controller asks for 64 MiB HMB; Pectin's 128 MiB cap is fine.
- **Linux boot config for reference:** `dtoverlay=clockworkpi-uconsole-cm5`,
  `vc4-kms-v3d-pi5,cma-384`, `ignore_lcd=1`, `dtparam=pciex1_gen=3`,
  `arm_freq=1800`, `gpu_mem=256`, `fbcon=rotate:1` on the reference image.
  Pectin does not need the overlay, but consider enabling
  `dtparam=pciex1_gen=3` in Pectin's `config.txt` for NVMe throughput
  (stability permitting).

### Panel timing and power

The uConsole panel is a JD9365 (`cwu50`) 720×1280 RGB888 DSI panel. Linux's
`cwu50` mode:

- pixel clock 61,111,240 Hz on the actual uConsole overlay (Linux `cwu50`
  default mode in the yota9 tree lists 61.02 MHz; the ClockworkPi overlay and
  DSI clock tree use 61.11124 MHz)
- hdisplay 720, hsync_start 750, hsync_end 765, htotal 780
- vdisplay 1280, vsync_start 1288, vsync_end 1290, vtotal 1306
- refresh ≈ 59.9 Hz, 4 lanes, burst video mode, sync pulses
- rotation 90° (panel is portrait; uConsole is held landscape)

Power rails (AXP228): `ALDO2` = 3.3 V `disp-vcc`, `DCDC3` = 1.8 V `sys-1v8`.
Audio also needs `ALDO1` = 3.3 V `audio-vdd`. The CM5 wireless module rails
(`ALDO3`, `DLDO1`, `ELDO1`–`ELDO3`) are marked `regulator-boot-off` in the
Linux overlay, so the AXP driver must enable them before `wifi::probe()`.

There are two panel variants (old and new). **This uConsole has the old
panel** (Linux logs `Detected old panel type`, drives GPIO8 as an active-low
reset output, and cycles it before init). Linux detects the variant by reading
GPIO8 as an input at probe time and can confirm it by reading DCS register
`0x04` before `SLPOUT` (`0x39` = new panel). Only the old panel needs the reset
pin cycled as an output. Keep support for both tables; default to the old
panel sequence for this unit and verify the DCS read on hardware.

DSI1 shares its MIPI block (`0x138000`) and D-PHY with the CAM1 port. The camera
driver selects CSI mode in that block when it probes, which stops the D-PHY and
turns the panel black, so it skips CAM1 on the uConsole. CAM0 is still probed.

## Board detection and pin ownership

Add a small `uconsole` platform module (`platform/bcm2712/uconsole.*`) with
state shared by the drivers:

1. **Probe after RP1 is available, before `header::start()` and before
   `display::register_display()`.** In `kernel/runtime/root_search.cpp`,
   `unblock_matching()` runs `rp1::initialize()`; `discover_board()` then runs
   `bootdev::init()`. The probe belongs at the start of `discover_board()`
   (after `mbox::init()`), so it runs before the display, audio and Wi-Fi
   bring-up in `connect_peripherals()`.
2. **Only probe on CM5 board types** (`0x18` CM5, `0x1a` CM5 Lite) and only
   when `pectin_uconsole` is not `0`. Configure GPIO0/1 as open-drain GPIO
   (function 5 / SYS_RIO, pad input + pull-up, output latch 0, drive enable
   toggled only to pull low), send a read of the AXP228 chip ID register, and
   accept only an ACK plus the verified ID. On failure, restore the saved
   pinmux/pad state and leave the pins untouched.
3. **Reserve internal pins from the 40-pin header controller.** GPIO0/1 are
   already reserved as HAT ID pins by `header::discover`; uConsole also owns
   GPIO2 (AXP IRQ), GPIO8 (panel reset), GPIO9 (backlight), GPIO10 (HP_DET) and
   GPIO11 (PA_EN). Add a `header::reserve(mask)` API or extend `header::Config`
   with a reserved mask that `bootdev::ports()` carries into `header::start()`.
   This prevents a macOS client from claiming internal pins. If the AXP/panel
   drivers mux the pins before `header::start()`, `pins.available()` would also
   reject them, but explicit reservation is required for pins that are not
   muxed until later (audio).
4. **Publish diagnostics.** Expose `PectinBoard=uConsole`, AXP chip ID/revision,
   panel variant and DSI/backlight state as IORegistry properties on the
   existing display/platform nodes and in `[pectin:uconsole]` kernel logs. Keep
   the Raspberry Pi model/revision reporting honest; do not fabricate an Apple
   model.

Why not use a device-tree overlay? Pectin does not run Linux drivers; the
overlay's nodes only exist to instantiate Linux drivers and describe GPIO/clock
wiring. Programming the fixed uConsole wiring directly keeps a single disk
portable between boards and avoids applying a CM5 overlay on non-uConsole CM5
carriers. The probe is cheap and reversible.

## AXP228 PMIC driver

Files: `drivers/power/axp228.hpp/.cpp` (register map, bit-banged I²C and device
state), with pure logic in a header so it can be compiled and tested on the
host, matching the style of `drivers/camera/cam_rp1_regs.hpp` and
`drivers/i2c/transaction.hpp`.

### Bit-banged I²C

AXP228 is at 7-bit address `0x34` on a two-wire bus with no hardware I²C
controller. Requirements:

- Open-drain only: never drive high. Release the line by clearing the RIO
  output-enable bit; pull low by clearing the output latch and setting
  output-enable. Keep the output latch at 0.
- Use bank-0 RIO SET/CLR aliases (`0x2000`/`0x3000`) so writes do not race with
  other GPIO users.
- Support a standard write (START, address+W, register, data..., STOP), a
  register read (START, address+W, register, repeated START, address+R, bytes,
  STOP), and single-byte read/write helpers. Support clock stretching with a
  bounded timeout on SCL release.
- Target 100 kHz first (5 µs half-period), with a compile-time/verified option
  for 400 kHz. Use `now_usec()` busy waits for short delays; do not sleep inside
  a transaction. Mask interrupts (`kpi_ml_set_interrupts_enabled(false)`) only
  around START/STOP if hardware shows edge timing problems; the Linux
  bit-banged bus works with interrupts enabled.
- Serialize all AXP accesses with one `IOLock` (`platform::ScopedIoLock`).
  Never call the bus from an interrupt handler; wake a worker instead.
- On probe failure, restore GPIO0/1 ctrl and pad registers exactly.

Register map (AXP221/223-compatible, per `include/linux/mfd/axp20x.h` and the
Linux AXP20x drivers):

| Register | Use in Pectin |
| --- | --- |
| `0x03` | chip ID (probe/verify on hardware) |
| `0x00` | power input status: AC/USB presence, `BIT(2)` battery charging |
| `0x01` | power operating mode: `BIT(5)` battery present, `BIT(3)` battery activated |
| `0x10` | output control 1: DC5LDO/DCDC1–5/ALDO1/ALDO2 enable |
| `0x12` | output control 2: ELDO1–3/DLDO1–4/ALDO3 enable |
| `0x13` | output control 3 (GPIO/LDO IO if used) |
| `0x21`–`0x25` | DCDC1–5 voltage |
| `0x28`–`0x2a` | ALDO1–3 voltage |
| `0x15`–`0x1b` | DLDO1–4 / ELDO1–3 voltage |
| `0x31` | battery V_OFF threshold |
| `0x32` | `BIT(7)` power-off control, `BIT(3)` lets the charger drive the orange charge LED (set at startup, as in ClockworkPi's battery driver); preserve all other bits |
| `0x33` | charge control 1: enable, target voltage, constant charge current |
| `0x36` | PEK timing (startup/shutdown masks; leave firmware defaults) |
| `0x40`–`0x45` | IRQ enable 1–6 |
| `0x48`–`0x4d` | IRQ status 1–6 (write a one to acknowledge) |
| `0x78`/`0x79` | battery voltage, 12-bit, 1.1 mV/LSB |
| `0x7a`/`0x7b` | charge current, 12-bit, 1 mA/LSB |
| `0x7c`/`0x7d` | discharge current, 12-bit, 1 mA/LSB |
| `0x82`/`0x83` | ADC enable 1/2; Pectin sets only `BIT(7)` battery voltage and `BIT(6)` battery current |
| `0xb9` | fuel gauge: `BIT(7)` valid, `BITS(6:0)` percent |

Bit positions and scaling must be verified against the AXP228 datasheet and the
values Linux reads on this uConsole; the table is a checklist, not a license to
hard-code unverified values.

The battery scaling follows Linux's `axp22x_adc_scale()`: 1.1 mV and 1 mA per
step. The 0.5 mA step used before belongs to the AXP20x family and would have
halved the current. The high register holds bits 11:4 and the low register bits
3:0. The fuel gauge is a plain percentage, without scaling. Linux read 4.12 V,
about 1.1 A and 100 % while charging on this uConsole with the same conversion.
No raw register dump exists to compare with.

### Regulators

Bring-up order:

1. Read and log output control 1/2 and the relevant voltage registers before
   changing anything.
2. Ensure `DCDC3` = 1.8 V and `ALDO2` = 3.3 V, and `ALDO1` = 3.3 V (audio).
   Program voltage fields only if they do not already match; enable the output
   bits with read-modify-write.
3. Enable the CM5 wireless rails (`ALDO3`, `DLDO1`, `ELDO1`–`ELDO3`) before
   `wifi::probe()`. Preserve their programmed voltages (the Linux overlay only
   marks them always-on/boot-off, with no voltage constraints).
4. Never turn off a rail another subsystem may be using. Keep a software
   reference/enable mask and log every write that changes an output bit.

The driver should run before `display::register_display()`, `wifi::probe()`
and `audio`, and must be idempotent if called twice.

### Power button (PEK)

The uConsole power button is the AXP228 PEK input, not the BCM2712 `PWR_GPIO`
used by Pi 5. The AXP interrupt is GPIO2, active low, level until the AXP IRQ
status is read.

Refactor `drivers/power/pwrbtn_bcm2712.cpp` into a shared HID power-button core
(the `PectinPi5PowerButton` IOHIDEventService, debouncer, Consumer/Power
keyboard events, statistics) plus two input backends:

- **BCM2712 backend**: existing `PWR_GPIO` reader/timer/IRQ path (unchanged).
- **AXP228 backend**: route GPIO2 through the RP1 GPIO bank-0 interrupt/MSI
  mechanism (same building block as `header::Interrupts`), wake a worker,
  read AXP IRQ status registers `0x48`–`0x4d`, write the set bits back to acknowledge, decode the
  PEK falling/rising edge bits (`AXP22X_IRQ_PEK_FAL_EDGE` in IRQ5 bit 5 and
  `PEK_RIS_EDGE` in IRQ5 bit 6), and feed press/release into the existing
  debouncer. Do not do I²C in the ISR.
- Keep the hardware PEK long-press shutdown behavior (AXP itself cuts power on
  a long hold) intact; do not rewrite `0x36` unless a documented need arises.
- **A short press locks the screen, or turns the display on again.** It never puts the uConsole to sleep: the key is easily
  pressed by accident. It also ends a sleep. Sleep starts from the Apple menu or when the uConsole is idle, as set in
  System Settings. A press of about 2.5 seconds shows the shutdown dialog.
  - loginwindow ignores a press of the power key under 0.35 seconds, sleeps after one under 1.5 and shows the dialog
    after a longer one. So the driver tells macOS of the power key only after one second. A shorter press is sent as
    one of the key with Touch ID: Consumer/Menu, counted once. macOS then locks, shows the lock screen and turns the
    display off five seconds after it appeared. On 31 December 2026 that was 8 to 12 seconds after the press.
  - *Alternative:* Control-Shift-Power, Apple's shortcut that turns the displays off. It was used before. The display
    goes off at once, but macOS locks only afterwards. On again, it showed the desktop or a lock screen that closed.
  - macOS turns the display off before it draws the lock screen, so the last picture is still the desktop. When the
    display is on again, the backlight therefore waits for the next picture, for half a second at most.
  - *Alternative:* `PowerButtonSleepsSystem` of loginwindow turns off the sleep, but a short press then does nothing.
  - *Tradeoff:* the dialog takes a second longer than on a Mac. At the login window, where there is no dialog, a long
    press still starts a sleep. The button of a Pi 5 keeps the behavior of a Mac.

### Battery telemetry and the macOS battery menu

Status: the menu shows the charge state on a uConsole. The percentage can be wrong: it is the AXP228's own estimate.
On 29 December 2026 it stayed at 100 through 244 mAh of measured use, while the voltage fell from 4068 to 3908 mV.
Voltage and current were not compared with an external meter.
On 31 December the gauge's design capacity (`0xe0`, `0xe1`) read zero and its charge counter (`0xe2`, `0xe3`) stood still
at 1.8 A. So the percentage comes from the voltage alone.
A test build set the capacity of 6000 mAh. The counter then agreed with the measured current within 3 % over a minute of
charging. Pectin doesn't set it yet, because the cells differ from one uConsole to another.

`drivers/power/battery_uconsole.cpp` publishes `PectinBatteryProvider`, a
subclass of Apple's `AppleCallbackPowerSourceProvider`. Apple's own
`AppleCallbackPowerSource` kext matches it, opens it with a callback and
publishes an `IOPMPowerSource`, which is what `powerd` looks for. The battery
menu, System Settings and `pmset -g batt` all read from `powerd`.

**Why not AppleSMC.** The earlier plan was to add battery keys to
`PectinPi5SMC`. On 26B131 that cannot work:

- `AppleSmartBatteryManager` does match `IOProviderClass = AppleSMC`, but the
  bundle on disk has no executable and the kext is not in the kernel collection
  that Pectin boots.
- `PectinPi5SMC` also rejects matching by kernel drivers on purpose.

The `B0AC`, `B0AV`, `B0CC`, `B0FC`, `B0RM` and `B0St` keys written for it had
unverified names and types and no reader, so they are gone.

**Alternatives.** Subclassing `IOPMPowerSource` directly would mean
reimplementing the merging, type fixes and change notices that Apple's callback
class already has. The callback class is in the kernel collection and has one
method to implement.

**What is reported.** Each update is a dictionary with these keys:

| Key | Source |
| --- | --- |
| `BatteryInstalled` | `0x01` bit 5 |
| `ExternalConnected`, `ExternalChargeCapable` | `0x00` bit 6 (AC-in available), or charging |
| `IsCharging` | `0x00` bit 2 |
| `FullyCharged` | external power, not charging and 100 % |
| `CurrentCapacity`, `MaxCapacity` | fuel gauge percent, 100 |
| `Voltage` | battery ADC, mV |
| `Amperage` | charge ADC (positive) or discharge ADC (negative), mA |

Cycle count, temperature, health and design capacity are not sent, because the AXP228 does not report them.
`TimeRemaining` is sent as unknown (`0xffff`). macOS does not work the time out by itself and shows 0:00 if the key
is missing.

- A present battery with an invalid fuel gauge reading produces no update.
  Sending 0 % could make macOS shut down.
- The provider is created only after a battery has been measured. A uConsole
  without cells, and every other board, has no power source at all.
- One thread reads the AXP228 every 5 seconds. It sends an update when the state
  or percentage changes, and voltage and current every 30 seconds. Apple's
  callback copies the dictionary and returns, so no client waits for I²C and no
  interrupt handler uses it.
- The charger registers, including `0x33`, are never written.

### Power off and restart

macOS shutdown calls `systemWillShutdown` on services in the power plane
(`platform/bcm2712/power_plane.hpp`). PSCI `SYSTEM_OFF`/`SYSTEM_RESET` go to
the Pi firmware; on the uConsole, the AXP228 must be told to cut power
(`0x32` bit 7) or the SoC halts while the PMIC stays on.

- Register the AXP service in the power plane with a `systemWillShutdown`
  override, following `drivers/ethernet/registry.cpp` and
  `drivers/storage/nvme/nvme_bcm2712.cpp`.
- On `will_power_off`: wait for the NVMe shutdown notification to finish. Add
  a small atomic "storage shutdown complete" flag set by the NVMe handler (and
  treat "no NVMe" as complete), wait up to a bounded timeout (for example 5 s),
  then set only bit 7 of `0x32` (read-modify-write, preserving CHGLED and other
  bits), wait ~500 ms, and acknowledge the power-plane call. The order matters:
  cutting AXP power immediately could leave the NVMe without its normal
  shutdown notification.
- On `will_restart`: do not touch AXP; let PSCI `SYSTEM_RESET` reset the SoC.
- AXP's own long-press hardware power-off remains the last-resort path.

### Sleep

A sleeping uConsole suspends to RAM: only the memory keeps its power, and the power key wakes it. That takes about 1 W
and lasts about 21 hours on a full charge. If the bootloader's settings or a device don't allow it, the uConsole uses
the shallow [sleep](runtime.md#sleep) of every Pi instead. The display and the cores stop, everything else keeps its
power, and the power key wakes it too.

On 31 December 2026 a uConsole with a user logged in came back from sleeps of 6, 15 and 51 minutes with the power key.
After the longest one the desktop was slow, because the video decoder had stopped earlier: a clip that began at 72 to
75 °C, as the chip cooled down, disabled it until the next start. The driver now declines such a clip and tries again
with the next. Later that day an unsaved document and a mounted USB drive (exFAT) came through a sleep of 9 minutes.
macOS started from NVMe is not tested yet.

#### Suspend to RAM

macOS asks the [EL2 code](../kernel/shim/el2.c) for `SYSTEM_SUSPEND`. EL2 turns the other cores off, saves the state
below and passes the request to Trusted Firmware-A, whose [patch](../third_party/tf-a/suspend.patch) hands it to the
bootloader. The bootloader has to report `suspend-to-ram` in the device tree.

- **EL2 brings the shared hardware back.** [board.h](../kernel/shim/board.h) reads the registers of the PCIe link to
  RP1, its interrupt messages, the pin functions, the mailbox interrupt and the display's and decoder's address
  translation before the suspend, and restores them before macOS runs again. Doing this in the kernel drivers would
  depend on their wake order: an access to RP1 before its link is up stalls the core. The price is a list of registers
  that must follow the drivers. It covers the D0 chip only. Every register on it has to exist: a missing one leaves an
  SError pending, and the firmware then stops instead of cutting the power.
- **Drivers bring back their own devices.** macOS calls `setPowerState` of each when it turns it off before a sleep and
  on after it. The SD card, the built-in panel, the GPU, the keyboard's USB controller and the AXP228 bus start anew in
  every sleep, also a shallow one: one path to maintain, tested without cutting the power, and the first three draw no
  current meanwhile. The NVMe drive does too. Wi-Fi and Bluetooth restart only if they lost their power. Every part has
  to declare that it can resume (`can_resume()` in [suspend_bcm2712.hpp](../drivers/power/suspend_bcm2712.hpp)), or the
  sleep is shallow. On 30 December 2026 macOS continued after four suspends of about 30 seconds in a row, with a USB
  drive attached but not mounted, and all parts came back.
  - *SD card.* Requests that arrive during the sleep wait. The card's cache is saved before its power goes. If that
    can't be confirmed, the card stays on. Another card in the slot afterwards leaves the disk offline. The controller
    forgets the setting that reports a card as present, so the driver writes it again after a loss of power.
  - *NVMe.* New requests wait while the driver finishes the others, flushes the drive and tells it to shut down. If the
    data can't be saved, the drive stays on. Afterwards the driver checks that it is the same drive before it sends
    the waiting requests. On 30 December 2026 four shallow sleeps worked, one during a read of 60 GB, and the drive
    was back after 0.16 seconds. Writes during a sleep and macOS started from NVMe are not tested.
  - *Panel.* The composing thread stops, then the panel goes to sleep and the DSI link off. Waking runs the
    initialization of a start again and shows the last picture.
  - *GPU.* Its page table is in memory and stays. Jobs that arrive during the sleep wait. The order is that of Linux:
    end its traffic to memory, cut the power, stop the clock, then hold the GPU in reset. Without the reset, the first
    access after the power returned stalled the bus, and the watchdog restarted the board.
  - *USB.* The keyboard, the trackball and the USB-A port are on one hub, and without power every device behind it
    forgets its address and settings. [restore.hpp](../drivers/usb/restore.hpp) remembers what macOS had set and
    repeats it before macOS looks, so a mounted drive stays mounted. It first checks that the device is the same, by
    its descriptors and serial number. A device that is missing, different or of a class other than hub, HID, storage
    or audio looks unplugged, and macOS finds it again. A key held down during the sleep is released.
    - *Alternative:* telling macOS that everything was unplugged is simpler, but loses mounted drives.
    - *Drives without a serial number* can't be told from another of the same model. While one is attached, the sleep
      leaves the power on.
    - *Tradeoff:* a drive that was changed in another computer during the sleep passes the check, and macOS would then
      write to it with outdated information. Linux has the same limit (`persist.rst`).
    - On 30 December 2026 the hub, the keyboard and a USB drive were back after 0.52 seconds, in all four suspends. A
      mounted drive is not tested.
  - *Audio.* Its clock, DMA controller and output block are set up again. Sound that was playing stops.
  - *AXP228 bus.* Only RP1's pins are set up again. The AXP228 keeps its own settings.
- **Waking.** The AXP228 interrupt goes to RP1, which has no power then. So the clock wakes the board every five
  seconds, and EL2 starts only the PCIe link to read the interrupt's pin, which the AXP228 holds low until the event is
  cleared. Without a press it suspends again. The key can take five seconds to act, and 15
  after the first five minutes: each look powers the board for one to two seconds. The press isn't lost meanwhile. On
  30 December 2026 one press each ended a suspend of 7.5 minutes, about five seconds later, and two of 2 and 3 hours.
  On 31 December macOS fell asleep by itself on battery, five seconds after the display went off, and a press woke it.
- **The login screen stays awake for an hour.** On battery macOS sleeps there too, about three minutes after a start.
  The network is then gone and the screen takes seconds to come on, so the uConsole looks as if it hung.
  [login-awake](../tools/uconsole/login-awake/) adds a launch agent for the login screen only: `caffeinate`, for one
  hour. The display still goes off. The agent ends with the login, and the settings of System Settings apply.
  - *Alternative:* a power assertion of a driver would need no installation, but the kernel only learns indirectly who is
    logged in.
  - *Tradeoff:* an hour at the login screen uses 6 to 8 Wh of the battery instead of about 1. A MacBook sleeps here.
    The limit keeps a forgotten uConsole from running empty.
- **The drivers follow the change of the system's capabilities.** macOS also wakes and sleeps again with the screen
  off, and then doesn't send the usual messages for sleep and power on. `kIOMessageSystemCapabilityChange` comes
  every time.
- **The watchdog's interrupt is scheduled again.** Its timer loses the next deadline with the power. Without a new one,
  nothing feeds the watchdog, and the board restarted within 30 seconds of waking.
- **A stuck driver restarts the board.** The watchdog's interrupt counts while macOS falls asleep or wakes up. After 60
  seconds it ends macOS with a panic that names the drivers at work. macOS has such a timer too, but it did not act.
- **A failure restarts the board.** EL2 starts the watchdog before it saves anything and leaves it running. On the CM5
  the countdown stands still while the power is off and is back at 16 seconds when the cores run again (bootloader of
  2 December 2026). If a step fails, EL2 restarts the board itself. If the bootloader never comes back from the
  suspend, only removing the batteries helps.
- **RP1 is off before the request.** Its USB, display and audio blocks access the memory on their own. EL2 ends that and
  resets RP1 through its PCIe link. If the firmware then refuses, EL2 restarts the board.
- **Interrupts are off before the request.** The bootloader waits until every core has powered down, and a pending
  interrupt keeps a core awake. EL2 disables them all and restores them afterwards.
- **`SDRAM_BANKLOW=3` excludes suspend to RAM.** With this bootloader setting for [faster memory](memory.md), a uConsole
  never came back from four suspends on 30 December 2026. Only removing the power helped. Without the line, the same
  version that had just failed came back. The bootloader of 2 December 2026 probably sets the memory up differently when
  it resumes, so its contents are out of place. The setting has to go for suspend to RAM, and the memory is slower then.
  With any value but the default, 1, or if the settings can't be read, sleep stays shallow. Other values are not tested.
- **The other cores come on between two suspends.** The firmware restarts them after each, and it only cuts the power once
  all cores are down. EL2 turns them on and off again, as Linux does. Whether the firmware part alone would do is not
  tested.
- **Record.** EL2 notes each stage [in memory](../platform/bcm2712/suspend_trace.h) that a restart by the watchdog
  is expected to keep. The next start logs it as `[pectin:suspend] last ...` and removes it. It is lost without power.
  The power button's registry entry shows the record too (`LastSuspend`, `LastSuspendStage`, `LastSuspendDetail`), and
  whether the bootloader supports it all (`SuspendToRAM`): the kernel's log has lost its first messages by the time anyone
  can read it.

**Tests without the power key.** A test build with the boot argument `pectin_s2ram=4` (`--extra-args` of
[pack.py](../kernel/pack.py)) ends every sleep by itself after about 30 seconds, so a script can repeat it. It falls back
to a shallow sleep as long as a part can't resume. `pectin_s2ram=2` always uses the shallow one. The drivers note each
step, and `LastSuspendDetail` holds the last one if the board hung (`note()` in
[power_plane.hpp](../platform/bcm2712/power_plane.hpp)).

#### Shallow sleep

- **Power key.** The AXP228 pulls GPIO2 low until its event is cleared over the bit-banged bus, which an interrupt
  handler cannot wait for. So the [handler](../drivers/power/pwrbtn_bcm2712.cpp) silences the pin and starts the
  button's timer, which clears the event and listens again. A sleep that begins in between ends at once, because the
  silent pin could not wake it. The interrupt also replaces reading the pin 50 times a second.
- **Other AXP228 events are off.** Nothing would clear them, and the line would stay low.
- **Shared interrupt.** RP1 reports all pins of the 40-pin header with one interrupt. A pin that an app watches for
  edges therefore ends a sleep too.
- **Keyboard and trackball.** They stay powered but don't wake the uConsole. The driver has to ask them for each
  report, and it doesn't run during sleep.
- **Fallback.** If the interrupt is not available, the button is polled and [dwc2_host.cpp](../drivers/usb/dwc2_host.cpp)
  holds a power assertion: the display goes off as usual, the board stays on. Otherwise only a long press, which cuts
  the power, would end the sleep.

**Power in a shallow sleep.** It saves little. On 29 December 2026 the battery's voltage fell at roughly half the rate of
an awake uConsole in 23 minutes, and the chip was at 67 °C right after waking, no cooler than before. The SD card and
the panel kept their power then. How much turning them off saves is not measured. An empty battery cuts the power without
a shutdown, in either sleep.

**Power in suspend to RAM.** About 1 W, against 6 to 8 W awake. On 31 December 2026 the AXP228's charge counter was read
before and after one sleep of 15 to 16 minutes each, with test builds that set its capacity:

| Looks at the power key | Power |
| --- | --- |
| Every 6 seconds, after five minutes every 16, with a USB drive | 1.0 W |
| The same without the USB drive | 1.0 W |
| One after 5 seconds, then none | 0.9 W |
| None | 1.8 W |

So the looks take about 0.1 W, and the first one saves more than all of them take. Something that macOS leaves on stays on
until the bootloader has run once. What that is and what takes the remaining 0.9 W is not known. The mobile data module
was off. A full charge of 6000 mAh lasts about 21 hours at 1 W, which is calculated, not tested.

### Shared Pectin services that stay off

- **USB-C device port.** It uses the same DWC2 controller as the built-in keyboard, which needs it as a host.
- **Power supply report.** It describes a USB-C supply on the Pi's own connector. The uConsole is powered through the AXP228.
- **Films without the GPU.** Pectin can give a film its own HVS plane. The uConsole's desktop is composed and turned
  first, and that step has no plane for a film, so films are drawn by the GPU.

## DSI panel driver

Files: `drivers/display/dsi_rp1.hpp/.cpp` (RP1 DSI1 + D-PHY + DMA + clock
setup), `drivers/display/panel_cwu50.hpp` (init tables and variant selection),
`drivers/display/backlight_ocp8178.hpp/.cpp`, and a small
`drivers/display/display_uconsole.*` backend that plugs into the existing
`IOMobileFramebuffer`/WindowServer path.

### Why a separate display backend

Pectin's current display path is tightly coupled to BCM2712 HDMI + HVS6:
`hdmi_kms` programs HDMI PHY/PLL/PixelValve/HVS, `display_bcm2712.cpp` owns
the IOMobileFramebuffer class, mode table, IOAV `TimingElements`, swap
machinery, HVS hardware cursor, direct V3D scanout, hot-plug DDC thread and
HDMI audio. The uConsole's panel uses none of the HDMI hardware. The RP1 DSI
block has its own DMA engine, which reads a linear framebuffer from memory and
sends it to the panel:

- Keep the **generic** parts of `display_bcm2712.cpp`: the
  `PectinMobileFramebuffer` class/vtable, `PectinMobileFramebufferUserClient`,
  swap ticket machinery, IOAV `TimingElements`/`ColorElements`, `DisplayAttributes`,
  hot-plug notification API, `SetCanvasSize`, `GetDisplaySize`, etc.
- Add a backend seam with operations: `probe()`, `init()`, `modes()`,
  `set_mode(timing, fb_pa, stride)`, `present(front_index)`, `blank(bool)`,
  `set_brightness(level)`, `vsync_irq()`.
- Existing HDMI/HVS remains the backend on Pi 5/CM5/500+. On uConsole, select
  the DSI backend early in `register_display()` and **do not** touch HDMI, the
  DDC/EDID mailbox or the HDMI hot-plug thread. The HVS composes into memory
  there, see "Hardware cursor".
- **Keep Pectin's V3D direct-to-scanout path** (`enable_dual_presentation`,
  `direct_acquire`, `direct_finish`): WindowServer renders straight into the
  desktop buffer through V3D, and a flip asks for a new composition.
  Only the HVS-specific part of `scanout_flip_for_display` is replaced by the
  DSI backend. A full-frame CPU copy path is kept only as a bring-up/diagnostic
  fallback (see "Performance budget").
- **Keep the HVS cursor plane.** The HVS composes the desktop and the cursor
  into memory, and the RP1 DSI DMA reads the result (see "Hardware cursor").
- Firmware display services are not required. Allocate the scanout buffer with
  pectin's contiguous DRAM allocator (`ScanoutStorage` /
  `platform::UncachedDmaRegion`, 64-byte aligned stride) instead of
  `alloc_vc_fb_safe` mailbox allocations, set the boot
  console `PE_Video` to that physical buffer (as the headless fallback does),
  and draw the boot frame with the existing `prepare_boot_frame`/text console
  helpers. Stage 1 (before the kext) still uses the firmware framebuffer, so on
  uConsole the panel is black until `register_display()` runs; an early
  Stage-1 logo is a later optional step, not part of this design.

### Performance budget

The panel is 720×1280 at ~60 Hz. One BGRA8888 frame is
`720 × 1280 × 4 = 3,686,400` bytes (3.52 MiB), so one full-frame pass at 60 Hz
is about **221 MB/s**. The CM5's LPDDR4X and the RP1 PCIe link can carry that
easily; the important thing is not to multiply full-frame passes or add CPU
copies.

| Path | Memory passes per frame | CPU per frame | Notes |
| --- | --- | --- | --- |
| Conservative (WindowServer surface + CPU copy to scanout + cache clean + DSI DMA read) | ~4–5 passes (~0.9–1.1 GB/s) | full-frame copy + cache clean/invalidate (~0.5–1.5 ms) | Works, but wastes CPU, cache and power and adds latency; cursor-only updates can force full-frame work. |
| Direct V3D scanout + DSI DMA | 2 passes (GPU write to scanout buffer + DSI DMA read, ~440 MB/s) | none for the frame | No cursor and a portrait desktop. Used when the composition below is unavailable. |
| Direct V3D scanout + HVS/MOP composition + DSI DMA (chosen) | 4 passes (GPU write, HVS read, MOP write, DSI DMA read, ~880 MB/s) | one short interrupt and a thread wake-up | Landscape desktop with a cursor. A cursor-only change costs the last three passes. Nothing is composed while nothing changes. |
| Direct scanout + WindowServer rotation 90° | 2 passes, more if WindowServer needs an intermediate picture | none | Not chosen: it leaves the cursor unsolved. |

Consequences for the design:

- **Do not disable direct scanout on uConsole.** The direct path is not tied to
  HVS: it hands WindowServer a linear BGRA DRAM buffer through
  `ScanoutBuffer`/`direct_acquire`, V3D renders into it, and the backend only
  has to "show buffer N". Here that means composing from buffer N. Keep
  `enable_dual_presentation` working so WindowServer negotiates this path.
- **No CPU copy on cursor movement.** A cursor move composes the whole frame
  again, but in the HVS and the MOP, at most once per frame of the panel.
- **Keep double buffering.** DSI DMA reads the buffer continuously. Flip by
  updating the shadowed DMA address at frame start so the panel never scans a
  buffer being drawn. Single-buffer mode is a bring-up fallback only.
- **Rotation costs no pass of its own.** The composition for the cursor
  rotates as well.
- **DSI DMA is the only consumer with a deadline.** At 221 MB/s it is well below
  the RP1 PCIe link and LPDDR4X limits. Watch `DPI_DMA_PANICS`/underflow
  counters during bring-up to confirm there is no starvation when the CPU/GPU
  are busy.

The simple "WindowServer surface → copy → scanout" path remains useful for
the first panel bring-up because it is easier to debug, but it should be a
diagnostic fallback, not the shipping path.

### Other performance risks and mitigations

These are the places outside the main scanout path where the uConsole port can
lose performance or responsiveness compared with upstream Pectin:

| Area | Risk | Mitigation / verification |
| --- | --- | --- |
| Boot medium (dual boot) | Running macOS from a microSD card makes app launches, Spotlight, swap and boot much slower than the NVMe that Ubuntu uses. | Treat microSD as bring-up only. Use a USB SSD or, once the Ubuntu backup/restore path is proven, a dedicated NVMe for macOS. Keep Ubuntu on NVMe and macOS on a fast separate drive if possible. |
| Direct-present negotiation | If `enable_dual_presentation` fails on the DSI backend, WindowServer falls back to a full-frame V3D TFU copy every frame (~2 extra passes, ~440 MB/s plus a GPU job per frame). | Log and verify the direct path is active on uConsole; make the fallback a diagnostic mode with an explicit counter/property. |
| Composition bandwidth | HVS and MOP add up to ~440 MB/s in short bursts, which could starve the DSI DMA. | The DSI DMA keeps its raised priority. Watch its underflow flags with the GPU, NVMe and USB busy. |
| HiDPI / scaling | Pectin advertises 2× HiDPI modes. A 1280×720 desktop at 2× canvas (2560×1440) quadruples compositing pixels and can force GPU scaling/copy paths. | Default to 1:1 1280×720 (native 1×), verify WindowServer's chosen canvas and `SetCanvasSize`; only enable 2× HiDPI if the user selects it, and measure GPU cost. |
| Cursor load | A trackball can report more often than the panel shows frames. | Requests only set a flag. One composition per panel frame shows the latest state. |
| DSI DMA bandwidth/QoS | RP1 DSI DMA reads ~221 MB/s continuously; heavy GPU/NVMe/USB traffic could starve it and cause underflow/tearing. | Use Linux's QOS/high-water values initially, keep 64-byte-aligned stride, watch `DPI_DMA_PANICS`/underflow counters under combined load, tune high-water/QOS if needed. |
| AXP228 bit-banged I²C | Polling battery/status with a 100 kHz bit-bang bus can spin CPU, hold a lock, or mask interrupts if done naively. | Run polling in a low-priority worker (every 5 s), keep interrupts enabled, and never touch I²C from a client or interrupt path. |
| Power-button / PEK | Polling GPIO2 at high rate wakes the CPU; I²C in the ISR would block. | Use the RP1 GPIO/MSI interrupt to wake a worker; no polling in steady state; decode PEK edges and debounce in the worker. |
| Backlight updates | Dragging the brightness slider can issue many OCP8178 frames; each frame is about 1 ms of bit-banging. | Fades are finer than the ten levels, so unchanged levels are skipped. |
| Thermal / fan | uConsole has no fan; sustained CM5 load in the closed case may throttle sooner than the reference Pi 5/CM5 IO board. | Keep Pectin's thermal monitoring/SMC keys, log throttling, and measure sustained clocks; this is a hardware limit, not a driver workaround. |
| AXP Wi-Fi rails | If the CM5 wireless rails are enabled at the wrong voltage or current limit, Wi-Fi throughput/range can drop or the link can reset. | Preserve the Linux overlay's rail voltages/defaults; verify ALDO3/DLDO1/ELDO1–3 values and Wi-Fi throughput after enabling them. |
| Kext size | New DSI/AXP/cursor code can crowd the fixed RX/RO windows and hurt instruction-cache locality or fail the build. | Measure headroom early, keep pure logic in host-tested headers, avoid new IOKit classes, and keep large tables in `.rodata`. |
| Audio (follow-up) | RP1's audio output is not on the display path, but its DMA/interrupt load adds to the system budget. | Keep audio DMA buffers small/standard, avoid polling, and measure combined display+audio load later. |

### Hardware cursor

macOS hands the pointer to the display as a separate layer, because Pectin
reports a hardware cursor (`IOMFBSupportsGPLite`). The RP1 DSI DMA reads one
linear buffer and has no overlay, so without further work the pointer is lost.

**Chosen: compose in the HVS and write the result to memory.** The BCM2712 has
two write-back blocks that take the place of a monitor on an HVS channel. The
MOP belongs to channel 2:

```
desktop (1280×720) ─┐
                    ├─ HVS channel 2 ─ MOP ─ one of two buffers (720×1280) ─ RP1 DSI DMA ─ panel
cursor ─────────────┘   (mirrors)      (transposes)
```

This keeps the display list, the cursor plane, its scaling and its clipping
from the HDMI path ([hvs_plane.hpp](../drivers/display/hvs_plane.hpp),
[cursor.hpp](../drivers/display/cursor.hpp)). It also solves the rotation, see
below. Geometry, register words and buffer states are in
[writeback.hpp](../drivers/display/writeback.hpp), which has host tests. The
register access is in
[writeback_engine.hpp](../drivers/display/writeback_engine.hpp) and the thread
in [compositor_uconsole.hpp](../drivers/display/compositor_uconsole.hpp).

Rules of the composition thread:

- Desktop flips, cursor changes and software-drawn frames only set a request.
  The thread takes all of them at once, at most once per frame of the panel.
- Before WindowServer owns the display, the thread composes ten times a second.
  Whoever draws in the boot framebuffer does not announce it.
- It writes a buffer only after the DSI DMA has taken the other one, and gives
  the DSI DMA a new address only after the MOP has finished.
- The MOP's interrupt (bit 1 of the display interrupt controller) ends the
  wait. The thread also looks at the busy bit every 5 ms, so a lost interrupt
  delays a frame instead of dropping it. After 30 ms it aborts the frame.
- WindowServer gets its old desktop buffer back when the next composition
  begins, since from then on nothing reads it.

Alternatives:

| Alternative | Why not |
| --- | --- |
| Cursor drawn by V3D into the desktop buffer | Needs a shader inside the kernel, saved background per buffer and a place in the GPU queue, where long jobs delay the pointer. Moves less memory per cursor change. Does not rotate. |
| Cursor drawn by WindowServer | Every pointer move draws the desktop again, and it departs from what macOS does on other displays. |
| Composition on the CPU | A full frame of uncached reads and writes on every change. |
| MOPLET, the second write-back block | Shares channel 1 with the second HDMI output and needs a routing change. |

Tradeoffs:

- About 440 MB/s of additional memory traffic when every frame changes: 221 to
  read the desktop and 221 to write the result. None while nothing changes.
- Up to one frame (17 ms) of additional latency for the desktop and the cursor.
- 7 MiB for the two output buffers.

**Failures.** Before macOS learns the shape of its display, the driver composes
one frame with a colored pixel in each corner and checks that all four arrive in
the right place. Nothing of this reaches the panel, which starts later. This is
a self-test at boot, which Pectin otherwise avoids. It is needed because the
shape cannot change afterwards and a wrong guess would leave a black panel. If
the test fails, the driver publishes the portrait 720×1280 display and the DSI
DMA reads the desktop directly, without a cursor.

If compositions fail later, the panel keeps the last good frame. After three
failures in a row the driver waits a second before each new attempt, and
WindowServer keeps running meanwhile. The driver does not switch to the portrait
shape while macOS runs, so a permanent failure looks like a frozen picture.

**A busy memory makes a composition slow, not wrong.** On 31 December 2026 a frame took 4.4 ms on a quiet uConsole,
up to 66 ms during a start and up to 230 ms while four cores copied memory. The core clock made no difference. The
driver used to give up after 30 ms, so after a login the picture could stand still for seconds. Now it gives up only
when the MOP has not advanced for 300 ms, or after a second. Under the same load no composition failed.

**Clocks.** Without a monitor, the firmware may leave the HVS at an idle clock.
The driver sets the display clock to its maximum through the mailbox, as the
HDMI driver does, before it touches the HVS or the MOP. If the mailbox refuses
and reports no running clock, it does not touch them. Linux also keeps the core
clock at 500 MHz or more during display changes. Pectin does not request that
here, because its mailbox interface has no core clock setting.

Not yet confirmed on hardware: that the clock request is enough without a
monitor, the interrupt, the start address of a plane that is read upwards, the
direction on the panel, and the behavior of the DSI DMA under this load.

### Clocks and D-PHY

RP1 clock setup for DSI1 (register offsets relative to the clock manager at
`0x18000`):

1. **MIPI1_CFG clock**: on the actual uConsole it runs at 50 MHz from XOSC
   50 MHz (divider 1; the base DT's 25 MHz assignment is overridden by the
   uConsole overlay's clock list). Program `0xd8` = 1, select XOSC (auxsrc 0),
   enable `0xd4` bit 11; read back and verify the rate.
2. **Verify PLL_SYS = 200 MHz** (read PLL registers; firmware/Pi boot already
   leaves it at the Linux assigned rate, and pectin's header/camera code
   already assumes 200 MHz for RP1 peripherals). Do not reprogram PLL_SYS if it
   is already correct; if it is not, use the RP1 clock-manager PLL formulas and
   preserve all other clock users.
3. **MIPI1_DPI clock**: source PLL_SYS (auxsrc 0), fixed-point divider for
   **61,111,240 Hz** (`div = round(200 MHz / 61.11124 MHz * 2^16)`), write
   `0x4034`/`0x4038`, select parent, enable `0x4030`. The Linux driver chooses
   PLL_SYS for RGB888 on 4 lanes because `bpp (24) < 8*lanes (32)`.
4. **Byte clock** is generated by the DSI D-PHY PLL, not the RP1 clock manager:
   verified target byte clock **45,833,333 Hz** (lane bit rate 366.6667 Mbps),
   which corresponds to the overlay's 61,111,240 Hz DPI clock. (The Linux
   driver's formula from a 61.02 MHz panel clock would give 45.765 MHz; the
   actual uConsole overlay/panel uses 61.11124 MHz / 45.83333 MHz and works.
   Replicate the verified pair.) The Linux `rp1dsi_dsi_setup` formula clamps
   byte clock to 10–187.5 MHz.
5. **D-PHY init**: the RP1 DSI host contains a Synopsys D-PHY with a test-bus
   interface (`DSI_PHY_TST_CTRL0/1`, PLL bias/charge pump/LPF/input-divider/
   loop-divider registers at test codes 0x10/0x11/0x12/0x17/0x18/0x19). Compute
   the PLL m/n divider from the 50 MHz reference to the 366.12 MHz VCO, select
   the D-PHY HS frequency range table entry for the actual VCO, program lane
   PN swaps (all 0 for uConsole), then release PHY reset/power. Implement the
   divider/table calculations as pure functions and host-test them. Keep the
   Linux `hsfreq_table` values as a reference table verified against the D-PHY
   databook.

### DSI host and panel init sequence

The RP1 DSI host is a Synopsys DesignWare MIPI DSI controller (register block
at `0x134000`). The bring-up sequence, independently implemented from the
register reference:

1. Map DMA/host/MIPI CFG blocks; confirm RP1 responds (not `0xFFFFFFFF`).
   Confirm the RP1 IOMMU (IOMMU5, referenced by the firmware DT for DSI) is
   disabled/bypassed, as it is for pectin's RP1 CSI camera path; DSI DMA
   addresses use `platform::phys_to_rp1_dma(fb_pa)` (`(1<<36) | phys`).
2. MIPI CFG (`0x138000`): select DSI mode (`CFG = 0`), enable only the DSI
   DMA interrupt (`INTE` bit 1). Route the MIPI1 interrupt through RP1 MSI
   (or poll as a fallback during bring-up).
3. Enable MIPI1_CFG clock; program D-PHY PLL/HS range; power up DSI host
   (`PWR_UP`), configure `CLKMGR_CFG` timeouts/escape divider, DPI VCID/color
   coding RGB888 (`0x005`), DPI polarity, packet handler (EoTp + BTA), command
   mode config (all-LP for DCS commands), PHY interface lane count (4-1),
   PHY timers from the HS frequency entry.
4. Send panel DCS commands in LP mode via `GEN_HDR`/`GEN_PLD_DATA` (short and
   long packets; support readback for panel ID):
   - ensure AXP228 rails `ALDO2`/`DCDC3` are on;
   - configure GPIO8 according to panel variant detection; for the old panel
     cycle reset (active-low) and release. Hold the clock lane in LP-11
     (`LPCLK_CTRL` = 0) across the reset: a cold panel ignores every command
     when the HS clock is already running;
   - `0x35` TE on (VBLANK mode), wait 120 ms with the panel still asleep;
   - read `0x04` (3 bytes): `buf[0] == 0x39` selects the
     new panel init table, otherwise the old table;
   - send the selected init table (register/value pairs), `0x11` again, wait
     ~120 ms, `0x29` display on, wait ~20 ms;
   - keep the init tables compact in `.rodata`; record the reference source.
5. Configure video mode: burst mode with sync pulses (`VID_MODE_CFG` burst +
   LP enables, matching the panel flags), video packet size = hdisplay,
   `VID_HSA_TIME`/`HBP_TIME`/`HLINE_TIME` computed in byte clocks from the
   timing above, `VID_VSA_LINES`/`VBP`/`VFP`/`VACTIVE` = 2/16/8/1280,
   `DPI_LP_CMD_TIM` from the vertical blanking budget, then switch to video
   mode and start the DSI transmitter.
6. Configure DSI DMA (`0x130000`): visible area 720×1280, sync width 15×2,
   back porch (including sync) 30×16, front porch 30×8, input format
   BGRA8888/XRGB8888 (masks `0x3fc`, shifts R=23/G=15/B=7) to output RGB888,
   stride 2880, QOS values as Linux, clear IRQ flags, enable frame-start/ready
   IRQ, set `CONTROL` (auto-repeat, high water 448, porch enables, arm) and
   write `DMA_ADDR_L/H` = `phys_to_rp1_dma(fb_pa)`. Verify the DMA address
   shadow latch behavior for flips.

### Backlight (OCP8178)

The backlight is a 1-wire EasyScale interface on GPIO9, not PWM. Linux uses a
10-level table `{0,1,4,8,12,16,20,24,28,31}` written as two bytes (0x72 and the
5-bit level), with microsecond bit timing (10/50 µs) and a shutdown/re-detect
sequence when coming from off.

- Implement a bit-bang encoder as a pure header: `enter_onewire()`,
  `write_byte()`, `set_level(0..9)`, with a small timing abstraction so the
  sequence can be host-tested. The frame is timed with busy waits. Interrupts
  stay enabled, so a long preemption inside a frame can still garble it.
- The first enable after power-up needs the re-detect sequence; steady-state
  brightness changes only send a data frame (no visible flash). Re-detect only
  when coming from level 0/blank.
- The panel comes up at level 9 until macOS sets a level. Levels 1–9 are
  available to the user and level 0 is for blanking, see
  [Brightness](#brightness).
- Set GPIO9 to GPIO function (SYS_RIO), output; ensure the latch starts at the
  off level before enabling output.

### Framebuffer, swap and vsync

- One fixed mode of 1280×720 at ~59.9 Hz, BGRA8888, stride 5120, 3,686,400
  bytes. Two desktop buffers for WindowServer and two portrait output buffers
  (stride 2880, the same size) for the panel. Without the composition, one mode
  of 720×1280 with stride 2880 in the same desktop buffers.
- WindowServer/V3D renders directly into the back desktop buffer
  (`direct_acquire`). A flip selects this buffer and requests a composition.
  The composition thread then writes the DMA address of the finished output
  buffer. That address is shadowed and takes effect at the next frame boundary.
- Route the MIPI1 interrupt through RP1 MSI to a handler analogous to
  `hvs_eof_irq_handler`: clear the DMA IRQ flags, log underflow (`DPI_DMA_PANICS`)
  at a bounded rate, advance vblank counters, wake the existing
  `vsync_notify_thread`. Mask/unmask the IRQ from
  `sync_vsync_irq_mask_locked()` when clients register vsync notifications.
  If MSI routing is not available during early bring-up, poll the IRQ flags
  from a timer thread and treat polling as a diagnostic fallback only.
- CPU cache rules match the existing scanout buffers: GPU/CPU writes to the
  framebuffer need the same clean/invalidate discipline used by the HVS path
  (`cpu_cache_clean_inv` after CPU-drawn boot frames); RP1 DSI DMA reads the
  same physical memory through the inbound window. Verify with a moving test
  pattern and underflow counters.
- Cursor: `hvs_cursor_ready` remains false, because no HVS channel feeds a
  monitor. `commit_planes_locked()` requests a composition instead of arming a
  display list.

### Rotation

The panel is 720×1280 portrait and its picture has to be turned clockwise by
90°, like Linux's `fbcon=rotate:1`. macOS sees a landscape 1280×720 display and
does not take part.

The MOP can only exchange rows and columns while it writes. That is a mirror
image at the diagonal. The HVS therefore mirrors every plane first: upside down
for a clockwise turn, left to right for a counterclockwise one. The position of
each plane is mirrored with its picture. `writeback::panel_turn` is the only
place that chooses the direction.

The rotation costs nothing beyond the composition that the cursor needs.
Rotation in WindowServer (System Settings) would leave the cursor unsolved and
make every user set it up. The panel's own MADCTL register can mirror, but does
not turn the scan direction. **Set Rotation back to Standard** if it was set to
90° for an earlier version.

### Modes, IOMobileFramebuffer properties and brightness

- Build one `DisplayModeEntry` from the panel timing with rows and columns
  exchanged (width 1280, height 720, refresh 59.9 Hz, pclk 61.11 MHz, h_blank
  26, h_fp 8, h_sw 2, v_blank 60, v_fp 30, v_sw 15, has-DTD flag set so IOAV
  receives exact porch values). The panel itself keeps its portrait timing. Mark
  it preferred. No EDID/DDC: do not call mailbox EDID/DDC, and skip the HDMI
  hot-plug thread. Set `fixed_timing = true` so `set_digital_out_mode` rejects
  size changes.
- The existing mode table publication (`DisplayAttributes`, `TimingElements`,
  `ColorElements`, `IODisplayEDID`) is reused. The panel is published with
  `external=false` and `primary=0`, so macOS treats it as the built-in display.
  For such a display QuartzCore draws in 64-bit `w40a` unless
  `CAEnableDeepFramebuffer` is false. The display driver refuses that format, so
  the panel would stay on the startup logo. The installer and both update
  scripts set the preference, see [runtime.md](runtime.md).
- `RequestPowerChange` (selector 12) / blanking must turn the panel off/on via
  DCS `0x28`/`0x10` plus backlight off/on. Today it only switches the backlight.

### Brightness

Status: implemented and host-tested, not yet working on a uConsole. The earlier
HID version was: the slider worked, but the brightness keys only with Control.

`drivers/display/brightness_uconsole.cpp` publishes `PectinBacklight`, an
`IOService` that acts as the backlight of a built-in panel.

This is the path on 26B131, found by disassembly:

1. ControlCenter handles the brightness keys. It treats the uConsole's keyboard
   as built in, and for such a keyboard it only looks for a built-in display
   with a brightness control. Holding Control selects another display.
2. The slider and the keys go through DisplayServices to corebrightnessd. For a
   display managed by SkyLight it needs `MinNits` and `MaxNits` capabilities.
3. SkyLight and QuartzCore pass the target in nits with the frame swap to
   IOMobileFramebuffer.framework.
4. That framework only acts if it has bound a control from
   BrightnessControl.framework to the framebuffer. A control that describes
   itself as built in binds to the framebuffer with `external` false.
5. BrightnessControl's backlight back end matches services with the property
   `backlight-control` and reads the range and the level from
   `IODisplayParameters`. The level to show comes with the frames, as on Macs
   with a display coprocessor: `IOMobileFramebufferSwapSetBrightness` puts a
   64-bit float in the swap request, and `brightness::show` reads it.
6. `EDRPotentialHeadroom` is published as 1. If it is absent, macOS assumes 2,
   treats the panel as capable of HDR and ramps its brightness. The property
   is data, because BrightnessControl ignores other types.

**Size.** For a built-in panel, macOS takes the size only from
`IOMobileFramebufferGetDisplayArea`, as two floats in inches. Pectin used to
answer with the resolution as integers, which reads as almost zero. The density
then became 2147483647 DPI, and a loop in MonitorPanel never ended: ControlCenter
used a whole core and several gigabytes a minute. The panel is now 111 x 62 mm,
computed from its 5-inch diagonal. The shorter side comes first, because SkyLight
swaps the two for a built-in panel.

**Alternatives.**

- A USB Monitor Control `IOHIDDevice` bound through `DisplayContainerID`. It
  keeps the panel external, so the brightness keys do nothing without Control.
  It was replaced.
- `force-brightness-control`, with which BrightnessControl sets
  `brightness-nits` on the service. The sandbox of WindowServer allows that only
  for the class `AppleARMBacklight`, so no level reached the driver.
- Making macOS see the keyboard as external. The panel really is built in, and
  how ControlCenter classifies the keyboard is not fully known.
- The `SPLCSetBrightness` and `SPLCGetBrightness` selectors (66 and 67) are not
  part of this path and behave as on the Pi 5.
- The paravirtual back end starts only when macOS sees a virtual machine. Pectin
  reports `kern.hv_vmm_present` as 0 to WindowServer and to the brightness
  service, see [runtime.md](runtime.md).

**True Tone.** The uConsole has no light sensor, so macOS must not offer True Tone.
CoreBrightness still does so for a built-in panel without a sensor: it assumes a
Mac whose sensor lost its calibration in a repair. It skips that assumption when
the device tree states that the machine has no color sensor. It reads
`als-supports-color` from the children of `/arm-io/aop/iop-aop-nub`, so
`platform/device-tree/light_sensor.py` adds a child with the value 0. The path
is named after an Apple coprocessor that the Pi lacks. No driver attaches to it:
Apple's need an `AppleA7IOPNub` provider, and there is no `als` child, which would
announce a light sensor. All boards get the entry because the image is universal.
CoreBrightness asks only for a built-in panel, so nothing changes on HDMI.
Apple's boot argument `als_R2R_supported=0` was tried first and does not work: in
26B131 it counts only for the first query, and later ones answer "supported".

**Lid.** The uConsole has no lid sensor and Pectin publishes no
`AppleClamshellState`, so nothing should trigger lid behavior.

**Scale.** The panel's luminance has not been measured. The range of 16 to 500
nits is nominal: 500 is what QuartzCore assumes when a display does not state
its maximum, and the levels in between follow the OCP8178 table. The driver
picks the nearest of levels 1 to 9. The
slider never reaches level 0, so it cannot switch the backlight off. After
blanking, the level that the user chose comes back.

**Tested.** On a uConsole, five requested levels from 0.2 to 1.0 each reached the
panel, and the brightness keys work without Control. After login ControlCenter
stays near 110 MB and idles. `ioreg -r -c PectinBacklight` shows the service and
the level in use, and the kernel log has `first brightness request` after the
first one.

## Keyboard, trackball and special buttons

The uConsole keyboard is an internal USB composite device `feed:0000`
(Clockwork uConsole Keyboard) behind the onboard USB hub. On Linux it
enumerates as:

- a standard boot/report-ID 6 keyboard (page 0x07), with LED output;
- a standard mouse/trackball interface (report IDs 2 and 7, relative X/Y and
  wheel/AC Pan);
- a System Control collection (page 0x01 usages around power/sleep/wake);
- a Consumer Control collection (page 0x0c: media/volume and similar keys);
- a vendor-defined interface (page 0xff31, usage 0x75, 32-byte reports),
  likely used for keyboard configuration/backlight control.

The hub is on BCM2712's internal USB 2.0 controller (a Synopsys DWC2 at
`0x1000480000`, GIC SPI 73), not on RP1's xHCI controllers, so Apple's xHCI
driver cannot reach it. `drivers/usb/dwc2_host.cpp` subclasses Apple's
`AppleUSB20HostController` for it, and everything above that (hub, composite
device, HID) is Apple's. `drivers/usb/dwc2.hpp` is the register engine.
A driver for only the keyboard and trackball would have been smaller, but would
have left out macOS's own HID handling and every other device on that hub.

The keyboard and trackball use Apple's HID drivers inside the kernel
(`IOUSBHostHIDDevice` and `IOHIDEventDriver`). For USB keyboards macOS normally
prefers AppleUserHIDDrivers, a separate process that ends with the last HID
device. Plugging a USB audio device into the USB-A port was seen to restart the
keyboard's microcontroller. The keyboard was back on the bus after 2.4 seconds,
but the process took about 24 seconds to come back from the microSD card.
`drivers/usb/keyboard_uconsole.cpp` therefore adds driver catalogue entries for
this keyboard that outrank the process.

- **What remains.** Input still stops while the microcontroller restarts. The
  likely cause is a dip of the 5 V supply, which was not measured.
- **Alternatives.** Keeping the process alive would need a made-up HID device.
  Hiding the disconnect from macOS would leave it with a device that has lost its
  state. A boot-time change of Apple's own entries would affect every keyboard.
- **Tradeoffs.** The entries match `feed:0000`, the default IDs of QMK, so another
  QMK keyboard with these IDs also gets the kernel drivers on a uConsole. The
  function that adds entries is not exported by the kernel, so its address has to
  be found again for each macOS build (`kernel/interfaces/26B131.json`).

Limits and tradeoffs:

- Interrupt endpoints are polled at most every 4 ms although the keyboard asks
  for 1 ms. It has three such endpoints, and the start-of-frame interrupts that
  split transactions need would otherwise run at about 8,000 a second.
- The hub holds an answer of the keyboard for one microframe (125 us) only. The driver used to count from the moment
  it saw the end of the start-split. While a USB drive was being read it saw that too late, lost about every fifth
  answer, and macOS reset the keyboard again and again. It now counts from the microframe of the start-split, and an
  answer that is still missed is no error, as on Linux.
- Isochronous endpoints work only for full-speed devices behind the hub, which
  is what the audio codec is. High-speed ones are refused.
- The root port never suspends.

### USB audio

The hub also carries a full-speed USB audio codec (`08bb:2902`), which Apple's
AppleUSBAudio drives. This has not been tried on hardware yet.

- **Schedule.** Each isochronous pipe keeps one of the eight host channels. In
  every 1 ms frame, IN packets start in microframe 0 and OUT packets in
  microframe 2, after the start-splits of the keyboard and trackball. More than
  188 bytes, such as 48 kHz 16-bit stereo with 192, take one more microframe per
  188 bytes. The interrupt handler launches each part. A part that is late loses
  its frame, which is reported as missed and never retried.
- **Buffers.** AppleUSBAudio queues output long before it has the samples and
  writes them as little as 1.5 ms ahead. The driver therefore copies each frame
  up to four frames ahead, and again in each of the two frames before it plays. If the
  worker thread is late, older data plays instead of a gap.
- **Time.** AppleUSBAudio derives its sample clock from bus frame numbers and
  completion times. The driver extends the 14-bit hardware counter to 64 bits
  with the system clock and reads it for every query. Apple's base class would
  extrapolate from one reading taken before the port reset.
- **Cost.** While frames are queued, the start-of-frame interrupt runs 8,000
  times a second, plus one interrupt per transaction and one worker wakeup per
  frame. DWC2's descriptor DMA could avoid that, but not for split transactions.
  Without a stream or a waiting split, the interrupt is off.

The uConsole's speakers and headphone jack are not wired to this codec.

### Built-in audio

[rp1_audio.hpp](../drivers/audio/rp1_audio.hpp) and
[rp1_audio_iokit.cpp](../drivers/audio/rp1_audio_iokit.cpp) publish the speakers and
the headphone jack as "Built-in Output": stereo, 16 bits, 48 kHz, with volume and
mute. They run only on a uConsole. This has not been tried on hardware yet.

By [ClockworkPi's schematic](https://github.com/clockworkpi/uConsole/tree/master/assets/schematics)
(mainboard V3.14), GPIO12 and GPIO13 carry RP1's PWM audio through a buffer and a
low-pass filter to both amplifiers and to the jack. `ALDO1` powers the buffer.

- **Channels.** RP1 sends the left channel to GPIO12, which the schematic wires to
  `AUDIO_R`. The driver therefore sets RP1's channel swap. Linux does not.
- **Clocks.** The audio PLL runs at 1,536 MHz, and a tenth of that clocks the output:
  48 kHz × 40 × 80. The PLLs of the display are not touched. If RP1's DMA clock is
  off, it runs from the system PLL's existing 100 MHz output, or else from the crystal.
- **DMA.** RP1's DMA controller reads the buffer that IOAudioFamily writes, as a ring
  of eight blocks. One interrupt per block, 47 a second, renews the ring and takes
  the time stamp when it wraps. Linux instead starts one transfer per period, which
  leaves a gap to the 32-sample FIFO if the interrupt is late.
- **Amplifiers.** GPIO11 is high only while something plays and no plug is in the
  jack. The PWM signal stays at its centre level between playbacks, as on Linux, so
  switching the amplifiers does not move it. The cost is that the output block and
  its clock keep running.
- **Headphones.** GPIO10 is high with a plug, as in ClockworkPi's
  `audio_3.5_patch.py`. Without one, the jack's contact ties the pin to the left
  channel, so the driver accepts a plug only if the pin stays high for 32 ms. Edges
  wake it. If the header's GPIO interrupt is not available, it looks when playback
  starts.

The output has one volume for both speakers and headphones, and macOS does not show
which of the two is in use.

The likely gaps are the uConsole-specific keys: brightness keys (which need to reach the DSI
backlight), power/sleep keys (which should use the same macOS power-key policy
as `PectinPi5PowerButton`), and any keyboard-backlight or vendor keys on the
0xff31 interface.

**Layer choice.**

1. **Do not use a userspace remapper** (Karabiner/hidutil/etc.): it would not
   work at the login window or during Setup Assistant, and conflicts with
   Pectin's no-extra-utilities design.
2. **Prefer a small kernel HID translation layer** in Pectin's kext, alongside
   the existing HID services. Keep standard keyboard/trackball usages
   untouched so macOS applies its normal layout/modifier handling. For the
   special delta, translate the uConsole HID usages/report IDs into native
   macOS events: brightness to the DSI backlight path, power/system-control to
   the existing Consumer/Power HID event path, and keyboard backlight to the
   vendor output report. This works before login and survives OS updates
   without flashing the keyboard.
3. **Keyboard MCU/QMK firmware is the fallback/tooling option**, not the
   primary integration. Remapping the internal keyboard firmware (e.g. a QMK
   port for uConsole) can make keys emit standard macOS-friendly usages and
   is useful for layout/Fn-layer changes, but flashing the MCU is riskier for
   users and cannot by itself implement macOS display-brightness policy or
   integrate with Pectin's backlight driver.

**Status: open, no code.** The usages that the special keys send were never
captured. The Linux facts show only which interfaces and collections exist. A
mapping table would be a guess, so there is none.

macOS handles the standard usages without help from Pectin: Consumer Brightness
Increment and Decrement (`0x0c/0x6f` and `0x0c/0x70`), volume and media keys, and
System Power and Sleep. If the keyboard sends the standard brightness usages, they
should drive the control described under [Brightness](#brightness).

What to capture on the uConsole:

1. The report descriptor of each `feed:0000` interface. On Linux, copy
   `/sys/class/hidraw/hidrawN/device/report_descriptor` for every matching
   `hidrawN`, or run `hid-recorder` from hid-tools, which also prints it.
2. The raw reports of every special key, one key at a time, press and release
   separately. Run `hid-recorder` on all three interfaces at once, because one
   key can use another interface than its neighbor. Cover each key alone, with Fn
   and with Shift+Fn:
   - brightness, volume, mute and keyboard backlight combinations
   - the gamepad-style buttons and the direction keys
   - the trackball button, the left and right mouse buttons, and Fn with the
     trackball
   - the power key, which is on the AXP228 and should produce no HID report
3. For each: interface number, report ID, usage page, usage, value on press and
   release, and whether it repeats while held. Note keys that send nothing: the
   keyboard's microcontroller handles those itself.
4. The action printed on the key, and the macOS action it should have.

On a uConsole that already runs macOS, `hidutil list --matching
'{"VendorID":0xfeed}'` and `ioreg -r -c IOHIDDevice -l` show the interfaces and
the `ReportDescriptor` property. They do not show the reports.

With this data, keep the mapping table small, data-driven and host-testable.
Unknown usages must pass through unchanged. Trackball buttons and scrolling should
remain standard mouse HID.

## Integration order in `root_search.cpp`
## Integration order in `root_search.cpp`

Proposed boot order (only when the AXP probe succeeds):

1. `rp1::initialize()` (existing, in `unblock_matching`).
2. `uconsole::probe()` in `discover_board()` after `mbox::init()`:
   - bit-bang probe AXP228; on success initialize AXP driver, enable rails
     (`DCDC3`, `ALDO1`, `ALDO2`, Wi-Fi rails), reserve GPIO0/1/2/8/9/10/11
     from the header config, enable PEK events and the battery ADC;
   - on failure restore pins and continue as a normal CM5.
3. `nvme::register_nvme()`, storage, RTC, etc. (existing).
4. `connect_peripherals()`:
   - `display::register_display()` selects the uConsole DSI backend, initializes
     DSI/panel/backlight, allocates framebuffers, publishes
     `PectinMobileFramebuffer` and starts the DSI vblank IRQ;
   - `header::start()` sees the reserved pins and does not offer them;
   - `wifi::probe()` runs after AXP enabled the Wi-Fi rails.
5. `finish_search()`:
   - `pwrbtn::start()` selects the AXP PEK backend on uConsole;
   - `battery::start()` starts the battery worker on uConsole;
   - `brightness::start()` publishes the panel's brightness control on uConsole.

The USB codec needs no step of its own (see [USB audio](#usb-audio)). Audio from
RP1 on GPIO12/13 starts from `finish_search()` too (see
[Built-in audio](#built-in-audio)). GPIO10–13 are reserved, and `ALDO1` powers it.

## Code layout and size budget

| File | Responsibility |
| --- | --- |
| `platform/bcm2712/uconsole.hpp/.cpp` | probe, shared board state, pin reservation, diagnostics |
| `drivers/power/axp228_regs.hpp` | pure register map, scaling, bit-bang transaction logic, host-testable |
| `drivers/power/axp228.hpp/.cpp` | IOKit integration: GPIO/RIO access, worker, rails, PEK, poweroff |
| `drivers/power/pwrbtn.cpp` (refactor) | shared HID power-button service + GPIO/AXP backends |
| `drivers/display/panel_cwu50.hpp` | panel timing, variant selection, DCS init tables |
| `drivers/display/dsi_rp1_regs.hpp` | DSI host/DMA/MIPI CFG/clock register definitions and calculations |
| `drivers/display/dsi_rp1.hpp/.cpp` | clock/PLL/D-PHY/host/DMA bring-up and scanout |
| `drivers/display/backlight_ocp8178.hpp` | EasyScale waveform/level table, host-testable |
| `drivers/display/writeback.hpp` | rotation, display list, MOP registers and buffer states, host-testable |
| `drivers/display/writeback_engine.hpp` | HVS/MOP start, interrupt, timeout and abort |
| `drivers/display/compositor_uconsole.hpp` | composition thread and the check at boot |
| `drivers/power/battery_uconsole.hpp/.cpp` | battery reports (host-testable) and the native power source |
| `drivers/display/brightness_uconsole.hpp/.cpp` | monitor control descriptor, nits and levels (host-testable) and the HID device |

Measure the current RX/RO/RW headroom before writing code (`./pectin-prepare
build`). Keep large tables and pure logic in headers compiled into existing
translation units where practical; avoid new IOKit classes except the
shared power-button backend and the display backend seam. Add host tests under
`tests/drivers/` in the existing pattern (`run_*.sh`, ASan/UBSan, no IOKit
dependencies) for:

- AXP bit-bang byte/START/STOP/ACK/clock-stretch generation and register
  read/write framing;
- AXP status/ADC/fuel-gauge decoding and rail enable masks;
- PEK edge → debounce → HID press/release mapping;
- OCP8178 level table and bit timing;
- panel variant selection and init table checksums;
- DSI timing/byte-clock/DPI-divider/D-PHY divider and register value
  calculation;
- DSI DMA register field packing for 720×1280 BGRA8888;
- display mode table / fixed-timing behavior.

## Milestones and hardware test plan

The Ubuntu installation stays on the NVMe; Pectin is booted from microSD or USB
(see [tools/uconsole/README.md](../tools/uconsole/README.md)) and tested over
serial/UART logs first.

**M1 — AXP228 and board detection (no display).**
Probe chip ID; dump registers; enable rails; verify Wi-Fi rails and
`wifi::probe()`; test PEK press/release HID events (observe logs; use external
USB/HID or a debug build); test battery telemetry and shutdown request
ordering with NVMe. Confirm normal CM5/Pi 5 boot is unchanged when AXP is
absent.

**M2 — DSI panel standalone.**
Enable clocks/D-PHY, send panel init, display a static test pattern or the
Pectin boot logo, drive backlight levels 0–9. Validate timing on a scope if
possible, read back panel ID, check underflow counters and D-PHY lock. Test both
panel variants if available.

**M3 — macOS desktop on DSI.**
Integrate the display backend: fixed 1280×720 mode, first the diagnostic copy
path, then the direct V3D scanout path with DSI DMA flips, vsync notifications,
HVS cursor and rotation, brightness control. Measure frame pacing, CPU/GPU usage,
cursor latency under load and DMA underflows in both paths. Verify WindowServer compositing, orientation,
blank/unblank, brightness slider, sleep/wake and reboot. Confirm HDMI/HVS still
works on Pi 5/CM5 after the refactor.

**M4 — Battery menu, shutdown and polish.**
Verify the menu bar percentage and charging state against `pmset -g batt`;
confirm poweroff cuts AXP power after NVMe shutdown; check restart; measure
frame pacing/CPU load and DMA underflow; test on battery only and with USB-C
power.

**M5 — Audio and upstream readiness.**
Add the [built-in audio output](#built-in-audio) on RP1; document limitations; run full host test
suite and hardware regression matrix; prepare upstream PR(s) with reference
notes and acknowledgments.

## Mobile data

ClockworkPi's 4G module is a SIMCom SIM7600G-H on the internal USB hub. `tools/uconsole/cellular/` makes it work in
macOS. It is optional and installed separately, because most uConsoles have no module.

| Part | What it does |
| --- | --- |
| Apple's `AppleUserECM` driver | Carries the data. The module shows up as an Ethernet adapter, for example `en2`. |
| [service.c](../tools/uconsole/cellular/service.c) | Runs as root. Turns the module on and off, sets the APN, reads the SIM, network and signal. |
| [Cellular Data](../third_party/macosonipad/) | The menu bar app and Control Center switch of macOSOniPad, built unmodified. |

**Power.** GPIO24 and GPIO15 control the module, with the order and times of ClockworkPi's `uconsole-4g-cm5`. macOS gives
a pin back when the program that claimed it closes, so the service keeps its connection open. The module is off when
mobile data is off, and during sleep. From off to connected takes 26 to 33 seconds.

**USB mode.** The module starts as product `9001`, a set of ports that no macOS driver takes. The service switches it once
to `9018`, a standard Ethernet adapter (CDC ECM), with `AT+CUSBPIDSWITCH=9018,1,1`. The module remembers this, so Debian
sees the new mode too. `AT+CUSBPIDSWITCH=9001,1,1` switches back. The AT commands go over interface 2 in both modes.

**Network settings.** The service adds the adapter as "Cellular", last in the service order, so Wi-Fi and Ethernet stay
the first choice. An existing entry for the adapter is kept. The APN and its password are in the module and in
`/Library/Preferences/org.pectin.uconsole.cellular.plist`, which only root can read.

**Roaming.** The module connects by itself wherever it finds a network, and has no setting against it. When roaming is not
allowed the service turns the radio off as soon as it sees a foreign network, and looks again every 15 minutes. Until then
the adapter is usable for a few seconds. Taking the interface down instead also stops the traffic, but the module then
doesn't report its link again until it restarts.

**Why not CommCenter.** macOS still contains it, but starts it only on some Intel Macs. It has no code that looks for a USB
modem, and System Settings has no page for it. The service and app need no change to Apple's files.

**The app's interface.** The service answers on the app's socket, `/var/run/j418_basebandd.sock`, with the names and fields
in [interface.txt](../third_party/macosonipad/interface.txt). Only administrators can use the socket. The app keeps its
own names, which is the price of using it unmodified and following its updates. A
[daily workflow](../.github/workflows/cellular-app.yml) looks for new revisions, stops when the interface changes, and puts
the moved pin on the branch `cellular-next` for a test on a uConsole.

Verified on a uConsole on LTE: IPv4 and IPv6, turning off and on in the app, a wrong and a corrected APN, reconnecting
after sleep, and the roaming block with a build that pretends to roam. macOS runs the app's
Control Center switch with its ad hoc signature. **Not tested:** a real foreign network, a SIM with a PIN, 3G and 2G, and a
module without a SIM.

## Following upstream

[uconsole-upstream.yml](../.github/workflows/uconsole-upstream.yml) looks for new upstream commits every day. It merges
them into the port, compiles the drivers, runs the host tests that need no Apple files and publishes the result as the
branch `uconsole-next`. `uconsole-next` is **not tested on a uConsole**. Build and try it, then move `uconsole-cm5` to it.
A conflict or a failed test opens an issue instead. Resolve it by merging `upstream/main` into `uconsole-cm5` by hand.

The check runs on Linux, because GitHub often has no free Mac. [linux.sh](../tools/uconsole/ci/linux.sh) installs LLVM and
[stand-ins](../tools/uconsole/ci/apple-compiler) for Apple's compiler commands. Six tests need macOS: `run_bootdev_tests`,
`run_nvstore_tests`, `run_ethernet_tests`, `run_startup_tests`, `run_usb_device_tests` and `test_boot`. A second job runs
everything on a Mac when one is free. The result doesn't wait for it, but a failure there opens an issue too.

GitHub runs schedules only from the default branch, and turns them off in a repository without activity for 60 days.

The workflow does not cover the size of the finished drivers, the bootable image or macOS itself. Those need the macOS
files, which cannot be redistributed, so they are built on a Mac.

## Risks and open questions

1. **Panel variant and reset polarity.** Resolved for this unit: old panel,
   GPIO8 active-low reset cycled by Linux. Still verify the exact old-panel
   init table/sequence and DCS readback on hardware.
2. **DSI DMA address translation and cache coherency.** Confirm IOMMU5 is
   bypassed and that `phys_to_rp1_dma(fb_pa)` works for DSI DMA; verify no
   underflows or stale frames with CPU/GPU writes.
3. **HVS and MOP without a monitor.** Clock, interrupt and direction need a test
   on hardware. The log lines that begin with `mop` show each step.
4. **Brightness control binding.** The HID control needs no change to
   `external` or `primary`. That WindowServer binds it is known from disassembly
   only. The nits scale is nominal.
5. **Kext size.** New code/tables may exceed the RX/RO windows; measure early
   and factor/compress tables if needed.
6. **GPIO2/3 and Linux overlay I2C1.** Linux's uConsole overlay muxes GPIO2/3
   as I2C1 while using GPIO2 as the AXP IRQ; Pectin must reserve GPIO2/3 and
   verify the AXP IRQ works with GPIO2 configured as a plain GPIO input.
6. **Boot logo latency.** Stage 1 has no DSI output, so the panel stays dark
   until the display driver starts it. The driver then draws the same logo as
   Stage 1 ([boot_logo.hpp](../drivers/display/boot_logo.hpp)). It stays until
   macOS draws its own startup screen, as on HDMI boards.
7. **Battery reporting.** The percentage can stay at 100 while the batteries
   drain. The gauge has no design capacity, so it doesn't count charge. Setting it
   needs the capacity of the cells.
   A low battery is untested.
8. **Power-off ordering.** The storage-shutdown handshake must be bounded and
   safe if NVMe never answers; hardware PEK long-press remains the fallback.
   EEPROM `POWER_OFF_ON_HALT=1` exists; still verify whether AXP `0x32` bit 7
   is required to cut carrier power on this unit.
9. **Composition latency and bandwidth.** Measure the pointer's latency, and
   check the DSI DMA's underflow flags with the GPU, NVMe and USB busy.
10. **Licensing.** Keep implementation independent from GPL Linux drivers;
   document references and verify panel init tables against panel/ClockworkPi
   documentation and hardware captures.

## References

- `raspberrypi/linux` rpi-6.12.y:
  - `drivers/gpu/drm/rp1/rp1-dsi/rp1_dsi.c`, `rp1_dsi_dsi.c`, `rp1_dsi_dma.c`
  - `drivers/gpu/drm/vc4/vc4_txp.c`, `vc4_hvs.c`, `vc4_kms.c`, `vc4_plane.c`,
    `vc4_regs.h` (MOP and HVS registers and their order)
  - `drivers/clk/clk-rp1.c`, `include/dt-bindings/clock/rp1.h`
  - `drivers/pinctrl/pinctrl-rp1.c`
  - `arch/arm64/boot/dts/broadcom/rp1.dtsi`
  - `drivers/mfd/axp20x.c`, `drivers/regulator/axp20x-regulator.c`,
    `drivers/power/supply/axp20x_battery.c`, `axp20x_adc.c`,
    `drivers/input/misc/axp20x-pek.c`, `include/linux/mfd/axp20x.h`
- `yota9/uconsole-cm5`: `overlay/uconsole-cm5-base-overlay.dts`,
  `overlay/uconsole-audio-cm5-overlay.dts`, `dkms/panel-cwu50.c`,
  `dkms/ocp8178_bl.c`, `dkms/axp20x*.c`
- ClockworkPi uConsole BSP and ak-rex `ClockworkPi-linux` (panel/backlight
  origins)
- Pectin: `drivers/display/display_bcm2712.cpp`, `drivers/camera/cam_rp1_csi.cpp`,
  `drivers/gpio/header.cpp`, `drivers/sensors/smc_pi5.cpp`,
  `platform/bcm2712/pcie.hpp`, `platform/bcm2712/power_plane.hpp`
