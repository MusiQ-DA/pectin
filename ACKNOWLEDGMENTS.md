# Acknowledgments

Special thanks to **Cam396** for showing how to adapt an Apple kernelcache for Raspberry Pi in [Project Malum](https://github.com/Cam396/ProjectMalum/tree/a927bb6c66b5605c71ae692988f9a9db268d65f0). Parts of pectin’s kernel translator, drivers and graphics stack build on that work, including the [USB bridge](docs/apple-usb.md#source-and-credit), fixed shader recipes, GPU programs, [Rosetta 2 support](docs/rosetta.md), the emulation of [complex-number](kernel/translation/complex_float.h) and [unaligned atomic](kernel/translation/unaligned.h) instructions and selected [HDMI settings and register write sequences](drivers/display/hdmi_kms_bcm2712.cpp). [Cam396’s license notice](third_party/licenses/cam396.txt) describes the scope of the MIT license for that work.

Thank you to the ravynOS community and the developers of the open-source projects below.

## Graphics and firmware

- **Mesa** provides the VideoCore VII compiler. The project adapts Mesa’s [V3D submission interface](graphics/v3d/mfv3d.h), [NIR options](graphics/v3d/nir_options.h), [command packing](graphics/v3d/mfv3d_cl.h), [render jobs](graphics/v3d/mfv3d_job.c) and [BC6H and BC7 tables](graphics/compiler/bc67.h). The [Mesa 26.3.2 notices](third_party/licenses/mesa.txt) cover these adaptations from V3D, V3DV, Gallium and Mesa’s texture formats and the [compiler patches](third_party/mesa/patches/). See also the [Mesa runtime notices](third_party/licenses/mesa-runtime.txt).
- **LLVM** provides the compiler infrastructure for [Metal shader translation](graphics/compiler/). The [LLVM and compiler-rt notices](third_party/licenses/llvm.txt) include the Unicode, OpenBSD, MD5 and xxHash notices for the statically linked LLVM Support library.
- **Trusted Firmware-A** provides the Raspberry Pi startup code used by the [timebase patch](third_party/tf-a/timebase.patch). The [suspend patch](third_party/tf-a/suspend.patch) adapts five commits by Tim Gover and Dom Cobley of [Raspberry Pi's fork](https://github.com/raspberrypi/arm-trusted-firmware) to that release: [`28f9ee9b75`](https://github.com/raspberrypi/arm-trusted-firmware/commit/28f9ee9b758a37dc7ec9cdde81f8dfaadf7c4649), [`3b8ca2728e`](https://github.com/raspberrypi/arm-trusted-firmware/commit/3b8ca2728e9869e2a299104766c42cad3310ea01), [`9c06610e59`](https://github.com/raspberrypi/arm-trusted-firmware/commit/9c06610e5960fa5793653bb9d24233d91a6d8fb5), [`d63f854caa`](https://github.com/raspberrypi/arm-trusted-firmware/commit/d63f854caa063a386735aaeb5da6f1aa4a776fbe) and [`e4d6694234`](https://github.com/raspberrypi/arm-trusted-firmware/commit/e4d66942347b661700aaac6e84d290202777aaf9). See the [TF-A 2.16.0 notices](third_party/licenses/tf-a.txt) and [runtime component notices](third_party/licenses/tf-a-runtime.txt).
- **RPi-Distro** packages the [Wi-Fi firmware](https://github.com/RPi-Distro/firmware-nonfree/blob/ebc0604ca8fdb9be70de35de546a665c4b150788/debian/copyright#L597-L599) and [Bluetooth firmware](https://github.com/RPi-Distro/bluez-firmware/blob/6851250bf9d51ff50e3c5b2cf2111e2419d4335b/debian/copyright#L6-L12). See the [Cypress terms](third_party/licenses/cypress.txt) and [Broadcom notice](third_party/licenses/broadcom.txt).

## Camera

The twelve settings in [`imx219_tune`](drivers/camera/cam_rp1_regs.hpp) are adapted from [Zephyr’s IMX219 driver](https://github.com/zephyrproject-rtos/zephyr/blob/b1f715b45efc9d36f757394d7128609842fdc76c/drivers/video/imx219.c#L118-L140), copyright 2022–2023 Circuit Valley and 2024–2025 tinyVision.ai Inc., under the [Apache License 2.0](third_party/licenses/zephyr.txt).

## USB-C port

The [DWC2 driver](drivers/usb/device/dwc2.hpp) is Pectin’s own. [TinyUSB’s driver](https://github.com/hathach/tinyusb/blob/69c6e5875ab69c84bbee600b11e03e315d6eeaa5/src/portable/synopsys/dwc2/dcd_dwc2.c), the [Linux driver](https://github.com/raspberrypi/linux/tree/62b7f1a1659cec9ec87828a82ec956b1d1c2f5fc/drivers/usb/dwc2) and Raspberry Pi’s [BCM2835 peripherals manual](https://pip.raspberrypi.com/documents/RP-008249-DS-bcm2835-peripherals.pdf#page=200) were references for the registers and the order of the steps. No code was copied.

## HEVC

- The decoder uses the [HM-16.22 reference tables](https://vcgit.hhi.fraunhofer.de/jct-vc/HM/-/blob/HM-16.22/source/Lib/TLibCommon/ContextTables.h). Those tables supply the [CABAC initialization values](media/hevc/lib/cabac.h), copyright 2010–2020 ITU/ISO/IEC, under the [HM BSD license](third_party/licenses/hm.txt). The [table generator](tools/hevc/contexts.py) checks the source header’s SHA-256 digest before generating the table.
- **WebKit** provides the two interface headers used to build the VideoToolbox provider. The headers are [external build inputs](docs/runtime.md#local-prerequisites) from a [pinned WebKit revision](media/hevc/spi/WEBKIT.rev), copyright 2020 Apple Inc. See [Apple’s two-clause notice](third_party/licenses/webkit.txt).

## USB

The driver for BCM2712’s internal USB 2.0 controller ([dwc2.hpp](drivers/usb/dwc2.hpp)) is an independent implementation. Register names, FIFO sizes and the BCM283x bus settings were checked against the `dwc2` driver in [Raspberry Pi’s Linux kernel](https://github.com/raspberrypi/linux/tree/rpi-6.12.y/drivers/usb/dwc2). No code was copied.

## uConsole display

**ClockworkPi’s `cwu50` panel driver** is the source of the two tables in [panel_cwu50_init.hpp](drivers/display/panel_cwu50_init.hpp): the registers, values, order and delays that start the panel. They were transcribed from `panel-cwu50.c` in [ClockworkPi’s kernel patch](https://github.com/clockworkpi/uConsole/blob/0e9fc3fd29c8c2d089ee92582068a6374a514cde/Code/patch/cm4/20230630/0001-patch-cm4.patch) (SHA-256 `78835d70ce913d30ced05c2204de953f83b88d5d027d6b77650e8c84988d5452`), which is marked `GPL-2.0+`. The tables were reformatted. The code that sends them is Pectin’s own. **The MIT license does not cover these tables.** Whether they can be part of an MIT-licensed release is not settled.

The panel’s timing and start order ([panel_cwu50.hpp](drivers/display/panel_cwu50.hpp)) and the levels and pulse lengths of the backlight ([backlight_ocp8178.hpp](drivers/display/backlight_ocp8178.hpp)) follow ClockworkPi’s `panel-cwu50.c` and `ocp8178_bl.c` in the same patch. The DSI host, D-PHY and DMA setup ([dsi_rp1_regs.hpp](drivers/display/dsi_rp1_regs.hpp)) follows the registers, values and order of [`rp1-dsi`](https://github.com/raspberrypi/linux/tree/rpi-6.12.y/drivers/gpu/drm/rp1/rp1-dsi) in Raspberry Pi’s Linux kernel, and the memory priority of the display that of its [`pcie-brcmstb`](https://github.com/raspberrypi/linux/blob/rpi-6.12.y/drivers/pci/controller/pcie-brcmstb.c). Both are under the GPL.

The composition for the uConsole's panel ([writeback.hpp](drivers/display/writeback.hpp)) is an independent implementation. The registers of the MOP and the HVS and the order of the writes were checked against the `vc4` driver in [Raspberry Pi’s Linux kernel](https://github.com/raspberrypi/linux/tree/rpi-6.12.y/drivers/gpu/drm/vc4). No code was copied.

## uConsole power

The registers and scaling of the AXP228 ([axp228_regs.hpp](drivers/power/axp228_regs.hpp)) were checked against the `axp20x` drivers in [Raspberry Pi’s Linux kernel](https://github.com/raspberrypi/linux/blob/rpi-6.12.y/include/linux/mfd/axp20x.h), and the charge LED setting against ClockworkPi’s changes to them in the patch above. No code was copied.

## uConsole mobile data

**Lessica's [cellular branch of macOSOniPad](https://github.com/Lessica/macOSOniPad/tree/research/j418-cellular)** provides the menu bar app and Control Center switch, under its MIT license. [build.sh](third_party/macosonipad/build.sh) builds the [pinned revision](third_party/macosonipad/source.sh) without changes and puts the license in the app. Pectin's [service](tools/uconsole/cellular/service.c) is an independent implementation for a different modem. Its commands, status fields and notifications follow that project's `j418_basebandd.c` and `j418_sc.m`, so the app can use it.

The pins and times that turn the module on and off come from ClockworkPi's `uconsole-4g-cm5` script. The AT commands come from SIMCom's SIM7500 and SIM7600 command manual.

## uConsole audio

The driver for RP1's audio output ([rp1_audio.hpp](drivers/audio/rp1_audio.hpp)) is an independent implementation. Registers, their values and the start order were checked against [`rp1_aout`](https://github.com/raspberrypi/linux/blob/rpi-6.12.y/sound/soc/raspberrypi/rp1_aout.c), [`dw-axi-dmac`](https://github.com/raspberrypi/linux/tree/rpi-6.12.y/drivers/dma/dw-axi-dmac) and [`clk-rp1`](https://github.com/raspberrypi/linux/blob/rpi-6.12.y/drivers/clk/clk-rp1.c) in Raspberry Pi’s Linux kernel, the block interrupt bit against [Zephyr’s DMA driver](https://github.com/zephyrproject-rtos/zephyr/blob/main/drivers/dma/dma_dw_axi.c), and clocks and pins against Raspberry Pi’s RP1 datasheet. The wiring comes from [ClockworkPi’s schematic and scripts](https://github.com/clockworkpi/uConsole). No code was copied.

## microSD queueing

**Raspberry Pi’s Linux kernel** is the reference for two things. Its [card list](https://github.com/raspberrypi/linux/blob/ba32401d1a428be5a16e4900d03ec8334f8e5a42/drivers/mmc/core/quirks.h) names the microSD cards that queue commands reliably and those with a broken cache, which [Pectin’s policy](drivers/storage/sdhci/card_queue.hpp) follows. Its [host driver](https://github.com/raspberrypi/linux/blob/ba32401d1a428be5a16e4900d03ec8334f8e5a42/drivers/mmc/host/sdhci-brcmstb.c) shows how the BCM2712 connects its command queue. Pectin takes these facts and none of the code, which is under the GPL.

## Board pictures

The picture of the Raspberry Pi 5 in [PectinTypes.bundle](platform/PectinTypes.bundle/) is rendered from Raspberry Pi’s [3D model](https://pip-assets.raspberrypi.com/categories/892-raspberry-pi-5/documents/RP-010082-CA-1-rpi-5%203D%20STEP%20-%20With%20Graphics%20large%20file.zip) (SHA-256 `1b38b554a317411bc60604f066ae004273e6c857778ecf997925ea0b56b44e0b`), copyright 2026 Raspberry Pi Ltd, under the [MIT license](third_party/licenses/raspberry-pi.txt), with a circle in place of the logo.

## Guided installer

The installer builds [Cam396’s APFS volume helper](https://github.com/Cam396/ProjectMalum/blob/2ef08c9931a2e3b185496e7c0b7191d1db89caf1/malum-xlate/apfs_grow.c) under the [MIT license](third_party/licenses/cam396.txt).

The installer uses [blacktop/ipsw](https://github.com/blacktop/ipsw) to open Apple’s encrypted images. [Raspberry Pi](https://github.com/raspberrypi/firmware) supplies the device trees and the BCM2712 D0 and USB-C overlays. RPi-Distro maintains the [wireless](https://github.com/RPi-Distro/firmware-nonfree) and [Bluetooth](https://github.com/RPi-Distro/bluez-firmware) firmware packages.

## Licensing

The [MIT license](LICENSE) covers original pectin code and documentation. Third-party components retain their own terms. The [license directory](third_party/licenses/) contains the notices included in the signed Metal bundle. See [runtime distribution](docs/runtime.md#runtime-distribution) for the scope of those notices and the separate restrictions on Apple software and firmware.
