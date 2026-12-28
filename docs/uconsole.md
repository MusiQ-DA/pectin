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
  USB audio devices plus `rp1_aout`/`googlevoicehat-soundcard`; verify the
  actual speaker/amp wiring before implementing audio).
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
| `0x32` | `BIT(7)` power-off control; preserve all other bits (AXP221/223/228 share CHGLED auto-control here) |
| `0x33` | charge control 1: enable, target voltage, constant charge current |
| `0x36` | PEK timing (startup/shutdown masks; leave firmware defaults) |
| `0x40`–`0x45` | IRQ enable 1–6 |
| `0x48`–`0x4d` | IRQ status 1–6 (read to acknowledge) |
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
  read AXP IRQ status registers `0x48`–`0x4d` to acknowledge, decode the
  PEK falling/rising edge bits (`AXP22X_IRQ_PEK_FAL_EDGE` in IRQ4 bit 5 and
  `PEK_RIS_EDGE` in IRQ4 bit 6), and feed press/release into the existing
  debouncer. Do not do I²C in the ISR.
- Keep the hardware PEK long-press shutdown behavior (AXP itself cuts power on
  a long hold) intact; do not rewrite `0x36` unless a documented need arises.
- The HID event semantics and debounce timing stay identical to the Pi 5 path so
  macOS loginwindow applies the same power-key policy.

### Battery telemetry and the macOS battery menu

Status: implemented and host-tested, not yet tested on a uConsole.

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

Cycle count, temperature, health, design capacity and time remaining are not
sent, because the AXP228 does not report them. macOS may show its own estimate
of the time remaining.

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
HDMI audio. None of HVS/HDMI exists for the uConsole panel, but the RP1 DSI
block has its own DMA engine that reads a linear DRAM framebuffer directly and
scans it out over MIPI DSI. That is actually simpler than HDMI:

- Keep the **generic** parts of `display_bcm2712.cpp`: the
  `PectinMobileFramebuffer` class/vtable, `PectinMobileFramebufferUserClient`,
  swap ticket machinery, IOAV `TimingElements`/`ColorElements`, `DisplayAttributes`,
  hot-plug notification API, `SetCanvasSize`, `GetDisplaySize`, etc.
- Add a backend seam with operations: `probe()`, `init()`, `modes()`,
  `set_mode(timing, fb_pa, stride)`, `present(front_index)`, `blank(bool)`,
  `set_brightness(level)`, `vsync_irq()`.
- Existing HDMI/HVS remains the backend on Pi 5/CM5/500+. On uConsole, select
  the DSI backend early in `register_display()` and **do not** touch HVS,
  HDMI, DDC/EDID mailbox or the HDMI hot-plug thread.
- **Keep Pectin's V3D direct-to-scanout path** (`enable_dual_presentation`,
  `direct_acquire`, `direct_finish`): WindowServer renders straight into the
  DSI scanout buffer through V3D, and a flip only updates the DSI DMA address.
  Only the HVS-specific part of `scanout_flip_for_display` is replaced by the
  DSI backend. A full-frame CPU copy path is kept only as a bring-up/diagnostic
  fallback (see "Performance budget").
- **Replace the HVS hardware cursor plane with a V3D GPU cursor.** The RP1
  DSI path has no cursor/overlay plane of its own (see "Hardware cursor" below),
  so the cursor is composited by V3D hardware into the scanout buffer using
  only the old/new cursor rectangles. Keep Pectin's upstream cursor parsing,
  scaling, clipping and premultiplication (`cursor::Update`/`Snapshot`); only
  the final "commit plane" step changes from an HVS display-list write to a
  small GPU overlay job. No CPU pixel loop and no full-frame copy on cursor
  movement.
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
| Direct V3D scanout + DSI DMA (target) | 2 passes (GPU write to scanout buffer + DSI DMA read, ~440 MB/s) | none for the frame; cursor is a tiny V3D overlay job | Same mechanism Pectin already uses on HDMI; no full-frame copy. |
| Direct scanout + WindowServer rotation 90° | +1 GPU pass (~660 MB/s total) | none | Rotation is composited by WindowServer/V3D directly into the scanout buffer. |

Consequences for the design:

- **Do not disable direct scanout on uConsole.** The direct path is not tied to
  HVS: it hands WindowServer a linear BGRA DRAM buffer through
  `ScanoutBuffer`/`direct_acquire`, V3D renders into it, and the backend only
  has to "show buffer N". For DSI that means writing the DMA address/stride
  shadow for buffer N and confirming the flip on the frame-start IRQ. Keep
  `enable_dual_presentation` working so WindowServer negotiates this path.
- **Do not do a full-frame CPU copy on cursor movement.** Use the V3D GPU
  cursor described in "Hardware cursor": it restores/saves only the old and
  new cursor rectangles and blends the cursor with V3D hardware. The work is a
  few KiB per move instead of 3.5 MiB, and it keeps the upstream cursor math
  and direct-scanout tuning.
- **Keep double buffering.** DSI DMA reads the buffer continuously. Flip by
  updating the shadowed DMA address at frame start so the panel never scans a
  buffer being drawn. Single-buffer mode is a bring-up fallback only.
- **Rotation costs one extra GPU pass, not a CPU copy.** If macOS rotates the
  display, WindowServer's rotated composite still goes directly into the DSI
  scanout buffer. That is ~660 MB/s of DRAM traffic, still small for CM5; the
  fallback V3D rotation pass has the same cost.
- **DSI DMA is the only extra DRAM consumer.** At 221 MB/s it is well below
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
| Rotation | If macOS does not rotate IOMobileFramebuffer displays, the fallback V3D rotation pass adds a full-frame GPU read+write per frame and may disable direct scanout. | Prefer WindowServer rotation; verify with the direct path active. If a V3D rotation pass is required, keep it as a single GPU pass into the scanout buffer and measure frame pacing. |
| HiDPI / scaling | Pectin advertises 2× HiDPI modes. A 720×1280 panel at 2× canvas (1440×2560) quadruples compositing pixels and can force GPU scaling/copy paths. | Default to 1:1 720×1280 (native 1×), verify WindowServer's chosen canvas and `SetCanvasSize`; only enable 2× HiDPI if the user selects it, and measure GPU cost. |
| GPU cursor load | A high-rate pointer can trigger many tiny V3D jobs; cursor jobs share the GPU with WindowServer and can add latency or keep clocks high. | Coalesce to one cursor composite per frame, priority-queue cursor work, measure latency and GPU busy time under load. |
| DSI DMA bandwidth/QoS | RP1 DSI DMA reads ~221 MB/s continuously; heavy GPU/NVMe/USB traffic could starve it and cause underflow/tearing. | Use Linux's QOS/high-water values initially, keep 64-byte-aligned stride, watch `DPI_DMA_PANICS`/underflow counters under combined load, tune high-water/QOS if needed. |
| AXP228 bit-banged I²C | Polling battery/status with a 100 kHz bit-bang bus can spin CPU, hold a lock, or mask interrupts if done naively. | Run polling in a low-priority worker (every 5 s), keep interrupts enabled, and never touch I²C from a client or interrupt path. |
| Power-button / PEK | Polling GPIO2 at high rate wakes the CPU; I²C in the ISR would block. | Use the RP1 GPIO/MSI interrupt to wake a worker; no polling in steady state; decode PEK edges and debounce in the worker. |
| Backlight updates | Dragging the brightness slider can issue many OCP8178 frames; each frame is about 1 ms of bit-banging. | Fades are finer than the ten levels, so unchanged levels are skipped. |
| Thermal / fan | uConsole has no fan; sustained CM5 load in the closed case may throttle sooner than the reference Pi 5/CM5 IO board. | Keep Pectin's thermal monitoring/SMC keys, log throttling, and measure sustained clocks; this is a hardware limit, not a driver workaround. |
| AXP Wi-Fi rails | If the CM5 wireless rails are enabled at the wrong voltage or current limit, Wi-Fi throughput/range can drop or the link can reset. | Preserve the Linux overlay's rail voltages/defaults; verify ALDO3/DLDO1/ELDO1–3 values and Wi-Fi throughput after enabling them. |
| Kext size | New DSI/AXP/cursor code can crowd the fixed RX/RO windows and hurt instruction-cache locality or fail the build. | Measure headroom early, keep pure logic in host-tested headers, avoid new IOKit classes, and keep large tables in `.rodata`. |
| Audio (follow-up) | RP1 I²S + AW8110 is separate; not on the display path, but audio DMA/interrupt load adds to the system budget. | Keep audio DMA buffers small/standard, avoid polling, and measure combined display+audio load later. |

### Hardware cursor

**Hardware constraint.** The uConsole panel is driven by the RP1 DSI1 DMA
engine, which scans a single linear framebuffer and has no cursor, overlay or
alpha plane. The BCM2712 HVS6 hardware cursor plane that Pectin uses on HDMI
feeds the HDMI pixel valves only; it cannot feed RP1 DSI. There is therefore
no display-controller cursor plane on this panel, and the upstream HVS cursor
code path cannot be reused unchanged.

**Chosen implementation: V3D GPU cursor.** V3D is still available on the CM5
and is already the renderer for WindowServer. Composite the cursor with the
GPU instead of the CPU:

1. **Reuse upstream cursor handling.** Keep `cursor::Update`/`Snapshot`
   (`drivers/display/cursor.hpp`): 26B131 layer 3 parsing, 128×128 source
   surface, scale up to 4, clipping/span math, straight-alpha input and
   premultiplication. This preserves the cursor behavior tuned on the Pi 5.
2. **Cursor bitmap BO.** Upload the premultiplied cursor image into a small
   GPU buffer (128×128 BGRA = 64 KiB) only when the bitmap changes, not on
   every move. The existing `Snapshot::upload` logic can fill it; cache-clean
   that small buffer once.
3. **Per-scanout-buffer background patch.** Each scanout buffer has a small
   GPU-accessible patch buffer for the area under the cursor (sized for the
   advertised maximum destination, at most 512×512 BGRA; allocate lazily for
   the largest cursor seen if 2 MiB total is undesirable). Before drawing the
   cursor into a buffer, copy the destination rectangle from the scanout
   buffer into that patch with V3D TFU; on a move/bitmap change, restore the
   old rectangle from the patch with TFU, save the new rectangle, then draw
   the new cursor. TFU handles rectangle copies with a source/destination
   byte offset and stride; no full-frame blit.
4. **Blend with V3D CLE.** Add a fixed, tiny 2D pipeline (quad vertex shader +
   fragment shader sampling the cursor BO, source-over premultiplied alpha
   blending, no depth, scissor set to the cursor rectangle) to Pectin's
   existing fixed-shader build (`graphics/metal/shaders/recipes.hpp` +
   `compile.cpp`). Emit its program words into a small generated header that
   the kernel build includes, like the other fixed pipelines. Submit it as a
   driver-internal V3D job targeting the scanout buffer BO
   (`v3d::map_screen_buffer`), owned by the kernel, using the existing
   `submit_cl`/v2 queue machinery. If embedding a shader proves too invasive
   for the first bring-up, a CPU rectangle blend is a diagnostic fallback
   only, not the target path.
5. **Ordering, coalescing and latency.** Apply the cursor overlay to the back
   scanout buffer after the WindowServer GPU job that drew that buffer completes
   (`direct_finish`/seqno wait), then flip on the DSI frame-start IRQ. A
   cursor-only update runs the small restore/save/blend job and flips at the
   next frame boundary without re-rendering the desktop. **Coalesce cursor
   updates to at most one composite per display frame**: keep the latest
   cursor position/bitmap and apply it once before the next vblank flip; do
   not submit a V3D job per HID report (a 100–1000 Hz trackball/mouse must not
   become 100–1000 GPU jobs per second). Give the cursor job a priority slot
   in the V3D queue so unrelated client jobs cannot stall the pointer behind a
   long 3D/compute job; it still waits only for the desktop job on the same
   buffer. Measure cursor latency under GPU load and compare with the HVS path;
   if V3D queue latency is unacceptable, revisit the CPU rectangle fallback as
   a bounded emergency path.
6. **Per-buffer cursor state.** When WindowServer renders a new desktop frame
   into a buffer, its pixels overwrite any previous cursor there: mark that
   buffer's cursor overlay invalid, then save the background under the current
   cursor rectangle and draw the cursor before flipping. When only the cursor
   moves, restore the old rectangle in the back buffer from its saved patch,
   save/draw the new rectangle, and flip. The front buffer is never modified
   while DSI DMA scans it.
7. **Cache and coherency.** The cursor BO upload is the only CPU-written
   cursor memory (clean once). All rectangle restores/saves and blending are
   GPU operations writing the scanout BO, matching the direct-scanout
   coherency model; verify DSI DMA sees the GPU writes without stale lines.

Cost per cursor move is bounded by the cursor rectangles (for a typical
128×128 cursor, a few tens of KiB of GPU copy/blend), not by the 3.5 MiB
frame, and it adds no CPU pixel work or full-frame bandwidth. This is the
closest hardware-accelerated equivalent to the upstream HVS cursor that the
RP1 DSI path allows.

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

- Fixed single mode 720×1280 @ ~60 Hz (exact timing above), BGRA8888, stride
  2880, frame size 3,686,400 bytes. Allocate two scanout buffers (7 MiB total)
  from contiguous uncached DMA memory; keep a single-buffer fallback.
- Reuse the existing swap/user-client machinery. In the fast path,
  WindowServer/V3D renders directly into the back scanout buffer
  (`direct_acquire`), the software cursor is composited into the same buffer
  after the GPU job completes, and `dsi_present(index)` writes the DMA
  address/stride for the new front buffer. The DMA address update is shadowed
  and takes effect at the next frame boundary; confirm the flip on the DSI
  frame-start IRQ and update `vbl_seq`/`vbl_ts_ticks` so `SwapWait` and
  `VSync` notifications work exactly as with HVS EOF. A diagnostic
  composited-surface copy path can be selected with a boot argument while
  bringing up the panel.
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
- Cursor: `hvs_cursor_ready` remains false and the HVS cursor init is
  skipped. The DSI backend consumes WindowServer's cursor surface/position
  updates and composites the cursor into the scanout buffer with the V3D GPU
  cursor path above (TFU rectangle save/restore + fixed CLE blend pipeline),
  synchronized with the desktop GPU job and vblank. WindowServer compositing
  the cursor into its desktop surface is a last-resort fallback, not the
  target path.

### Rotation

The panel is physically 720×1280 portrait; the uConsole is used landscape.
First version: advertise the native 720×1280 mode and rely on macOS display
rotation (System Settings → Displays → Rotation 90°) so WindowServer rotates
its composited frame before the swap copy. This requires no extra GPU pass and
works with the software cursor. Verify that IOMobileFramebuffer displays offer
rotation on 26B131; if they do not, fall back to a V3D rotation pass from the
composited surface into the 720×1280 scanout buffer (and keep direct scanout
disabled). The panel's MADCTL register can flip/mirror but is not a general
90° rotation substitute; do not rely on it for desktop rotation.

### Modes, IOMobileFramebuffer properties and brightness

- Build one `DisplayModeEntry` from the panel timing (width 720, height 1280,
  refresh 59.9 Hz, pclk 61.02 MHz, h_blank 60, h_fp 30, h_sw 15, v_blank 26,
  v_fp 8, v_sw 2, has-DTD flag set so IOAV receives exact porch values). Mark
  it preferred. No EDID/DDC: do not call mailbox EDID/DDC, and skip the HDMI
  hot-plug thread. Set `fixed_timing = true` so `set_digital_out_mode` rejects
  size changes.
- The existing mode table publication (`DisplayAttributes`, `TimingElements`,
  `ColorElements`, `IODisplayEDID`) is reused. For a built-in panel, evaluate
  `external=false` and the appropriate `primary` value against WindowServer's
  behavior on 26B131; keep the current external-style properties as a
  fallback if internal-panel mode introduces clamshell/lid behavior. Verify
  `DisplayCount=1`, `DisplayWidth/Height`, `DPTimingModeId`, and
  `GetDigitalOutState=1`.
- `RequestPowerChange` (selector 12) / blanking must turn the panel off/on via
  DCS `0x28`/`0x10` plus backlight off/on. Today it only switches the backlight.

### Brightness

Status: implemented and host-tested, not yet tested on a uConsole.

`drivers/display/brightness_uconsole.cpp` publishes `PectinDisplayBrightness`, an
`IOHIDDevice` that follows the USB Monitor Control class: usage `0x80/0x01` with
one 16-bit feature element, VESA Virtual Controls Brightness (`0x82/0x10`).

This is the path on 26B131, found by disassembly:

1. The slider and the brightness keys go through DisplayServices to
   corebrightnessd. For a display managed by SkyLight it needs `MinNits` and
   `MaxNits` capabilities.
2. SkyLight and QuartzCore pass the target in nits with the frame swap to
   IOMobileFramebuffer.framework.
3. That framework only acts if it has bound a control from
   BrightnessControl.framework to the framebuffer. For an external display the
   control's container ID must equal `DisplayContainerID`.
4. BrightnessControl's HID back end matches usage `0x80/0x01` and reads
   `kUSBContainerID`. `PectinDisplayBrightness` carries the UUID that the
   framebuffer already has.

`external` and `primary` therefore stay as they are.

**Alternatives.**

- The `SPLCSetBrightness` and `SPLCGetBrightness` selectors (66 and 67) are not
  part of this path. Their uConsole mapping is gone and they behave as on the
  Pi 5 again.
- The backlight back end (`IODisplayParameters`, `backlight-control`) describes
  itself as built in, and has no container ID. It binds only to a framebuffer
  with `external` false, which also changes how macOS treats the panel and may
  turn on clamshell behavior.
- The paravirtual back end starts only when macOS sees a virtual machine. Pectin
  reports `kern.hv_vmm_present` as 0 to WindowServer and to the brightness
  service, see [runtime.md](runtime.md).

**Scale.** The panel's luminance has not been measured. The range of 16 to 500
nits is nominal: 500 is what QuartzCore assumes when a display does not state
its maximum, and the levels in between follow the OCP8178 table. macOS writes
hundredths of a nit, and the driver picks the nearest of levels 1 to 9. The
slider never reaches level 0, so it cannot switch the backlight off. After
blanking, the level that the user chose comes back.

**Open.** Whether WindowServer binds the control on the uConsole, and how nine
steps look during a fade. `hidutil list` and `ioreg -c IOHIDDevice` should show
the device, and the startup log shows `bright get` and `bright set` on the first
read and write.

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

Limits and tradeoffs:

- Interrupt endpoints are polled at most every 4 ms although the keyboard asks
  for 1 ms. It has three such endpoints, and the start-of-frame interrupts that
  split transactions need would otherwise run at about 8,000 a second.
- Isochronous endpoints, and so USB audio on this hub, are not supported yet.
- The root port never suspends.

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

Audio (RP1 I²S on GPIO12/13, AW8110 on GPIO11, HP_DET GPIO10) is a separate
follow-up in `drivers/audio`; reserve GPIO10/11 now, and enable `ALDO1` in the
AXP driver so audio bring-up only needs the RP1 I²S/amplifier path.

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
| `drivers/display/cursor_gpu.hpp/.cpp` | reuse `cursor::Snapshot`; TFU patch/restore + CLE blend job, per-buffer cursor state |
| `drivers/display/display_uconsole.hpp/.cpp` | display backend: framebuffer, swap/vsync, brightness, V3D GPU cursor integration |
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
Integrate the display backend: fixed 720×1280 mode, first the diagnostic copy
path, then the direct V3D scanout path with DSI DMA flips, vsync notifications,
V3D GPU cursor, brightness control. Measure frame pacing, CPU/GPU usage,
cursor latency under load and DMA underflows in both paths. Verify WindowServer compositing, rotation 90°,
blank/unblank, brightness slider, sleep/wake and reboot. Confirm HDMI/HVS still
works on Pi 5/CM5 after the refactor.

**M4 — Battery menu, shutdown and polish.**
Verify the menu bar percentage and charging state against `pmset -g batt`;
confirm poweroff cuts AXP power after NVMe shutdown; check restart; measure
frame pacing/CPU load and DMA underflow; test on battery only and with USB-C
power.

**M5 — Audio and upstream readiness.**
Add RP1 I²S/AW8110 audio separately; document limitations; run full host test
suite and hardware regression matrix; prepare upstream PR(s) with reference
notes and acknowledgments.

## Risks and open questions

1. **Panel variant and reset polarity.** Resolved for this unit: old panel,
   GPIO8 active-low reset cycled by Linux. Still verify the exact old-panel
   init table/sequence and DCS readback on hardware.
2. **DSI DMA address translation and cache coherency.** Confirm IOMMU5 is
   bypassed and that `phys_to_rp1_dma(fb_pa)` works for DSI DMA; verify no
   underflows or stale frames with CPU/GPU writes.
3. **macOS rotation support on IOMobileFramebuffer.** If display rotation is
   not offered for this IOMFB, implement the V3D rotation pass.
4. **Brightness control binding.** The HID control needs no change to
   `external` or `primary`. That WindowServer binds it is known from disassembly
   only. The nits scale is nominal.
5. **Kext size.** New code/tables may exceed the RX/RO windows; measure early
   and factor/compress tables if needed.
6. **GPIO2/3 and Linux overlay I2C1.** Linux's uConsole overlay muxes GPIO2/3
   as I2C1 while using GPIO2 as the AXP IRQ; Pectin must reserve GPIO2/3 and
   verify the AXP IRQ works with GPIO2 configured as a plain GPIO input.
6. **Boot logo latency.** Stage 1 cannot show the logo on DSI until the kext
   initializes the panel; acceptable for bring-up, revisit later if needed.
7. **Battery reporting.** The power source is untested on hardware. Compare
   voltage, current and percentage with Linux, and check plugging, unplugging
   and a low battery.
8. **Power-off ordering.** The storage-shutdown handshake must be bounded and
   safe if NVMe never answers; hardware PEK long-press remains the fallback.
   EEPROM `POWER_OFF_ON_HALT=1` exists; still verify whether AXP `0x32` bit 7
   is required to cut carrier power on this unit.
9. **GPU cursor latency and coherency.** The V3D cursor job shares the GPU
   with WindowServer; verify priority/ordering, cursor latency under heavy GPU
   load, absence of cursor tearing at 60 Hz and coherency of TFU/CLE writes
   read by DSI DMA. If embedding the fixed CLE pipeline is too costly, the CPU
   rectangle path is only a fallback.
10. **Licensing.** Keep implementation independent from GPL Linux drivers;
   document references and verify panel init tables against panel/ClockworkPi
   documentation and hardware captures.

## References

- `raspberrypi/linux` rpi-6.12.y:
  - `drivers/gpu/drm/rp1/rp1-dsi/rp1_dsi.c`, `rp1_dsi_dsi.c`, `rp1_dsi_dma.c`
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
