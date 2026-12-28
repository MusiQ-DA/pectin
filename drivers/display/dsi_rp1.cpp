/* RP1 DSI1 + cwu50 panel + OCP8178 backlight bring-up for the uConsole.
 *
 * Standalone M2 path: programs the RP1 clocks, D-PHY, DSI host and DMA,
 * initialises the panel and scans out a static BGRA8888 test pattern. The
 * IOMobileFramebuffer backend integration will reuse these primitives.
 */

#include "dsi_rp1.hpp"

#include "backlight_ocp8178.hpp"
#include "dsi_rp1_regs.hpp"
#include "panel_cwu50.hpp"
#include "uconsole.hpp"

#include "platform.hpp"
#include "rp1.hpp"
#include "vma2_kpi.hpp"

namespace pectin::uconsole_display {
namespace {

struct State {
    bool initialized = false;
    bool ready = false;
    uint64_t fb_phys = 0ULL;
    uint32_t stride = 0u;
    MmioRegion dma;
    MmioRegion host;
    MmioRegion cfg;
    MmioRegion clocks;
    MmioRegion control;
    MmioRegion rio;
    MmioRegion pads;
    bool backlight_ready = false;
    uint8_t backlight_level = 0u;
    platform::UncachedDmaRegion fb;
};
State g{};

void delayUs(uint32_t us) noexcept { udelay(us); }

void delayMs(uint32_t ms) noexcept {
    if (!ms) return;
    kpi_IOSleep(ms);
}

template <class Ready>
bool waitFor(Ready &&ready, uint32_t tries, uint32_t delay_us) noexcept {
    for (uint32_t i = 0; i < tries; ++i) {
        if (ready()) return true;
        delayUs(delay_us);
    }
    return ready();
}

void logHex(const char *label, uint32_t value) noexcept {
    char line[48];
    size_t pos = 0u;
    while (label && label[pos] && pos + 1u < sizeof(line)) { line[pos] = label[pos]; ++pos; }
    if (pos + 11u >= sizeof(line)) { line[sizeof(line)-1u] = 0; uconsole::debug_log(line); return; }
    line[pos++] = '='; line[pos++] = '0'; line[pos++] = 'x';
    static constexpr char kHex[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4) line[pos++] = kHex[(value >> shift) & 0xfu];
    line[pos] = 0;
    uconsole::debug_log(line);
}

void setPinLevel(uint32_t pin, bool high) noexcept {
    const uint32_t bit = uconsole::kRioBit(pin);
    g.rio.wr32(high ? uconsole::kRioSetAlias + uconsole::kRioOut
                    : uconsole::kRioClrAlias + uconsole::kRioOut, bit);
    platform::dsb_sy();
}

void configureOutputPin(uint32_t pin, bool initial_high) noexcept {
    const uint32_t bit = uconsole::kRioBit(pin);
    g.rio.wr32(uconsole::kRioClrAlias + uconsole::kRioOe, bit);
    setPinLevel(pin, initial_high);
    const uint32_t pad = g.pads.rd32(uconsole::kPadOff(pin));
    g.pads.wr32(uconsole::kPadOff(pin),
                (pad & ~uconsole::kPadOutDisable) | uconsole::kPadInputEnable |
                    uconsole::kPadSchmittEnable | uconsole::kPadDrive4mA);
    const uint32_t ctrl = g.control.rd32(uconsole::kGpioCtrlOff(pin));
    g.control.wr32(uconsole::kGpioCtrlOff(pin),
                   (ctrl & ~(uconsole::kCtrlFuncselMask | uconsole::kCtrlIrqReset)) |
                       uconsole::kCtrlFuncselGpio);
    g.rio.wr32(uconsole::kRioSetAlias + uconsole::kRioOe, bit);
    platform::dsb_sy();
}

void configureInputPin(uint32_t pin) noexcept {
    const uint32_t bit = uconsole::kRioBit(pin);
    g.rio.wr32(uconsole::kRioClrAlias + uconsole::kRioOe, bit);
    const uint32_t pad = g.pads.rd32(uconsole::kPadOff(pin));
    g.pads.wr32(uconsole::kPadOff(pin),
                (pad & ~(uconsole::kPadOutDisable | uconsole::kPadPullDownEnable | uconsole::kPadDriveMask)) |
                    uconsole::kPadInputEnable | uconsole::kPadPullUpEnable | uconsole::kPadSchmittEnable |
                    uconsole::kPadDrive4mA);
    const uint32_t ctrl = g.control.rd32(uconsole::kGpioCtrlOff(pin));
    g.control.wr32(uconsole::kGpioCtrlOff(pin),
                   (ctrl & 0xfe0u) | uconsole::kCtrlFuncselGpio | uconsole::kCtrlIrqReset);
    platform::dsb_sy();
}

bool readPin(uint32_t pin) noexcept {
    return ((g.rio.rd32(uconsole::kRioIn) >> pin) & 1u) != 0u;
}

bool mapBlocks() noexcept {
    const uint64_t base = rp1::base();
    if (!base) return false;
    if (!g.dma.map(base + dsi::kDsiDmaOffset, 0x1000u) ||
        !g.host.map(base + dsi::kDsiHostOffset, 0x1000u) ||
        !g.cfg.map(base + dsi::kMipiCfgOffset, 0x1000u) ||
        !g.clocks.map(base + dsi::kClocksOffset, 0x5000u) ||
        !g.control.map(base + uconsole::kGpioBank0Offset, 0x4000u) ||
        !g.rio.map(base + uconsole::kRioBank0Offset, 0x4000u) ||
        !g.pads.map(base + uconsole::kPadsBank0Offset, 0x80u)) return false;
    return g.host.rd32(dsi::kDsiPwrUp) != 0xffffffffu;
}

void dphyTransaction(uint8_t test_code, uint8_t test_data) noexcept {
    g.host.wr32(dsi::kDsiPhyTstCtrl1, static_cast<uint32_t>(test_code) | (1u << 16));
    g.host.wr32(dsi::kDsiPhyTstCtrl0, 0u);
    (void)g.host.rd32(dsi::kDsiPhyTstCtrl1);
    g.host.wr32(dsi::kDsiPhyTstCtrl1, test_data);
    g.host.wr32(dsi::kDsiPhyTstCtrl0, 1u << 1);
}

void dphyInit() noexcept {
    g.host.wr32(dsi::kDsiPhyRstz, 0u);
    g.host.wr32(dsi::kDsiPhyTstCtrl0, 1u << 1);
    g.host.wr32(dsi::kDsiPhyTstCtrl1, 0u);
    g.host.wr32(dsi::kDsiPhyTstCtrl0, (1u << 1) | 1u);
    delayUs(1u);
    g.host.wr32(dsi::kDsiPhyTstCtrl0, 1u << 1);
    delayUs(1u);

    const uint64_t target_vco = 8ull * dsi::kByteClockHz;
    const auto pll = dsi::dphyPll(dsi::kXoscHz, target_vco);
    if (pll.valid) {
        const uint32_t vco_mhz = static_cast<uint32_t>(pll.vco_hz / 1000000u);
        const auto &hs = dsi::hsfreqRange(vco_mhz);
        dphyTransaction(dsi::kDphyHsRxCtrlLane0, static_cast<uint8_t>(hs.hsfreqrange << 1));
        dphyTransaction(dsi::kDphyPllDivCtrlOffset, 0x30u);
        dphyTransaction(dsi::kDphyPllInputDivOffset, static_cast<uint8_t>(pll.n - 1u));
        dphyTransaction(dsi::kDphyPllLoopDivOffset,
                        static_cast<uint8_t>(0x80u | ((pll.m - 1u) >> 5)));
        dphyTransaction(dsi::kDphyPllLoopDivOffset, static_cast<uint8_t>((pll.m - 1u) & 0x1fu));
        dphyTransaction(dsi::kDphyClkPnSwap, 0u);
        dphyTransaction(dsi::kDphyD0PnSwap, 0u);
        dphyTransaction(dsi::kDphyD1PnSwap, 0u);
        dphyTransaction(dsi::kDphyD2PnSwap, 0u);
        dphyTransaction(dsi::kDphyD3PnSwap, 0u);
        klog("[pectin:uconsole] DPHY PLL m=%u n=%u vco=%lluHz hsfreq=0x%02x\n",
             pll.m, pll.n, static_cast<unsigned long long>(pll.vco_hz), hs.hsfreqrange);
    } else {
        klog("[pectin:uconsole] DPHY PLL calculation failed\n");
    }
    delayUs(1u);
    g.host.wr32(dsi::kDsiPhyRstz, dsi::kDsiPhyRstzShutdownz);
    delayUs(1u);
    g.host.wr32(dsi::kDsiPhyRstz, dsi::kDsiPhyRstzShutdownz | dsi::kDsiPhyRstzRstz);
    delayUs(1u);
}

void enableDpiClock() noexcept {
    const auto divider = dsi::clockDivider(dsi::kPllSysHz, dsi::kDpiClockHz);
    uint32_t ctrl = g.clocks.rd32(dsi::kClkMipi1DpiCtrl);
    g.clocks.wr32(dsi::kClkMipi1DpiCtrl, ctrl & ~dsi::kClkCtrlEnable);
    platform::dsb_sy();
    g.clocks.wr32(dsi::kClkMipi1DpiDivInt, divider.div_int);
    g.clocks.wr32(dsi::kClkMipi1DpiDivFrac, divider.div_frac_reg);
    ctrl = g.clocks.rd32(dsi::kClkMipi1DpiCtrl);
    /* DPI clock parent is AUX source 0 (PLL_SYS): SRC must be AUX_SEL (1). */
    g.clocks.wr32(dsi::kClkMipi1DpiCtrl,
                  (ctrl & ~(dsi::kClkCtrlAuxSrcMask | 0x1fu)) | 1u | dsi::kClkCtrlEnable);
    platform::dsb_sy();
    logHex("clk: cfg", g.clocks.rd32(dsi::kClkMipi1CfgCtrl));
    logHex("clk: dpi", g.clocks.rd32(dsi::kClkMipi1DpiCtrl));
    logHex("clk: dpidiv", g.clocks.rd32(dsi::kClkMipi1DpiDivInt));
    logHex("clk: dpifrac", g.clocks.rd32(dsi::kClkMipi1DpiDivFrac));
    logHex("clk: cfgsel", g.clocks.rd32(dsi::kClkMipi1CfgSel));
    logHex("clk: dpisel", g.clocks.rd32(dsi::kClkMipi1DpiSel));
}

void configureClocks() noexcept {
    // MIPI1_CFG: xosc 50 MHz / 1, auxiliary source 0, SRC=AUX_SEL.
    uint32_t ctrl = g.clocks.rd32(dsi::kClkMipi1CfgCtrl);
    g.clocks.wr32(dsi::kClkMipi1CfgCtrl, ctrl & ~dsi::kClkCtrlEnable);
    platform::dsb_sy();
    g.clocks.wr32(dsi::kClkMipi1CfgDivInt, dsi::kMipiCfgDiv);
    g.clocks.wr32(dsi::kClkMipi1CfgCtrl,
                  (ctrl & ~dsi::kClkCtrlAuxSrcMask & ~0x1fu) | 1u | dsi::kClkCtrlEnable);
    platform::dsb_sy();
}

bool waitCmdFifo() noexcept {
    return waitFor([]() noexcept { return (g.host.rd32(dsi::kDsiCmdPktStatus) & 0x0fu) == 0x5u; }, 256u, 100u);
}

void setLpCommands(bool lp) noexcept {
    uint32_t vid = g.host.rd32(dsi::kDsiVidModeCfg);
    if (lp) vid |= dsi::kDsiVidModeLpCmdEn;
    else vid &= ~dsi::kDsiVidModeLpCmdEn;
    g.host.wr32(dsi::kDsiVidModeCfg, vid);
    g.host.wr32(dsi::kDsiCmdModeCfg, lp ? dsi::kDsiCmdModeAllLp : 0u);
    (void)g.host.rd32(dsi::kDsiCmdModeCfg);
}

bool sendHeader(uint32_t header) noexcept {
    if (!waitCmdFifo()) return false;
    g.host.wr32(dsi::kDsiGenHdr, header);
    return waitCmdFifo();
}

bool dcsWrite(uint8_t cmd, uint8_t data, bool has_data) noexcept {
    const uint32_t di = has_data ? 0x15u : 0x05u;
    return sendHeader(di | (static_cast<uint32_t>(cmd) << 8) |
                      (has_data ? (static_cast<uint32_t>(data) << 16) : 0u));
}

bool dcsRead(uint8_t cmd, uint8_t *buf, size_t len) noexcept {
    if (!buf || !len) return false;
    if (!sendHeader(0x06u | (static_cast<uint32_t>(cmd) << 8))) return false;
    if (!waitFor([]() noexcept {
            const uint32_t v = g.host.rd32(dsi::kDsiCmdPktStatus);
            return (v & ((1u << 6) | (1u << 4))) == 0u;
        }, 1024u, 100u)) return false;
    size_t i = 0u;
    while (i < len) {
        if (g.host.rd32(dsi::kDsiCmdPktStatus) & (1u << 4)) break;
        const uint32_t v = g.host.rd32(dsi::kDsiGenPldData);
        for (unsigned j = 0; j < 4u && i < len; ++j, ++i)
            buf[i] = static_cast<uint8_t>((v >> (8u * j)) & 0xffu);
    }
    return i >= len;
}

void logPanelRead(const char *label, uint8_t reg) noexcept {
    uint8_t value = 0u;
    if (dcsRead(reg, &value, 1u)) {
        logHex(label, value);
    } else {
        uconsole::debug_log(label);
        uconsole::debug_log("  no reply");
    }
}

bool hostInit() noexcept;

/* Reset the panel and read its DCS ID while it is still asleep. */
bool probePanel(panel_cwu50::Variant variant, uint8_t &id) noexcept {
    if (panel_cwu50::resetPinCycled(variant)) {
        configureOutputPin(uconsole::kPanelResetPin, true);
        setPinLevel(uconsole::kPanelResetPin, false);
        delayMs(panel_cwu50::kResetPulseMs);
        setPinLevel(uconsole::kPanelResetPin, true);
        delayMs(panel_cwu50::kResetHoldMs);
    }
    /* Follow panel-cwu50: SLPOUT starts the charge pumps, so it must not
     * precede the power setup in the init table. */
    setLpCommands(false);
    (void)dcsWrite(dsi::kDcsSetTearOn, 0x00u, true);
    delayMs(panel_cwu50::kIdReadWaitMs);
    return dcsRead(dsi::kPanelIdRegister, &id, 1u);
}

/* Log every word that differs from the working Linux state. */
void logDifferences(const char *label, const MmioRegion &region, uint32_t first,
                    const uint32_t *expected, uint32_t count) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t offset = first + 4u * i;
        const uint32_t value = region.rd32(offset);
        if (value == expected[i]) continue;
        logHex(label, offset);
        logHex("  value", value);
    }
}

void logEnvironment() noexcept {
    // Captured on the reference unit under Linux 7.1.4 with the panel lit.
    static constexpr uint32_t kMipiCfg[] = {
        0u, 0u, 0u, 0u, 0x100000u, 0u, 0u, 0u, 0u, 0u, 0u, 2u, 0u, 0u, 0x4d495049u, 1u, 7u, 6u, 0u, 0u, 3u, 0u,
    };
    static constexpr uint32_t kClocks[] = {
        0u, 0u, 1u, 0u, 1u, 2u, 1u, 0u, 4u, 0u, 1u, 0u, 1u, 0u, 0u, 0u,
    };
    logDifferences("env: mipi", g.cfg, 0u, kMipiCfg, sizeof(kMipiCfg) / sizeof(kMipiCfg[0]));
    logDifferences("env: clk", g.clocks, 0u, kClocks, sizeof(kClocks) / sizeof(kClocks[0]));
    logHex("env: pwrup", g.host.rd32(dsi::kDsiPwrUp));
    logHex("env: phyrstz", g.host.rd32(dsi::kDsiPhyRstz));
    logHex("env: mode", g.host.rd32(dsi::kDsiModeCfg));
    logHex("env: rio out", g.rio.rd32(uconsole::kRioOut));
    logHex("env: rio oe", g.rio.rd32(uconsole::kRioOe));
    logHex("env: rio in", g.rio.rd32(uconsole::kRioIn));
    logHex("env: pad volt", g.pads.rd32(0u));
}

bool panelInit() noexcept {
    configureInputPin(uconsole::kPanelResetPin);
    delayUs(100u);
    const bool pin_high = readPin(uconsole::kPanelResetPin);
    auto variant = pin_high ? panel_cwu50::Variant::old_panel : panel_cwu50::Variant::new_panel;
    klog("[pectin:uconsole] panel ID pin %s -> assuming %s panel\n",
         pin_high ? "high" : "low",
         variant == panel_cwu50::Variant::old_panel ? "old" : "new");
    uconsole::debug_log(pin_high ? "dsi: id pin high (old)" : "dsi: id pin low (new)");

    uint8_t id = 0u;
    bool replied = probePanel(variant, id);
    logHex("panel: id first", replied ? id : 0xffffffffu);
    if (!replied) {
        /* Bring-up experiment: find which step brings the panel to life. */
        uconsole::debug_log_rails();
        delayMs(1000u);
        replied = probePanel(variant, id);
        logHex("panel: id wait", replied ? id : 0xffffffffu);
    }
    if (!replied) {
        const bool cycled = uconsole::cycle_panel_rail();
        uconsole::debug_log(cycled ? "panel: aldo2 cycled" : "panel: aldo2 cycle failed");
        replied = probePanel(variant, id);
        logHex("panel: id aldo2", replied ? id : 0xffffffffu);
    }
    if (!replied) {
        g.host.wr32(dsi::kDsiLpclkCtrl, 2u);
        g.host.wr32(dsi::kDsiPwrUp, 0u);
        g.host.wr32(dsi::kDsiPhyRstz, 0u);
        delayMs(20u);
        const bool restarted = hostInit();
        replied = restarted && probePanel(variant, id);
        logHex("panel: id host", replied ? id : 0xffffffffu);
    }
    if (replied && panel_cwu50::variantFromId(id) == panel_cwu50::Variant::new_panel)
        variant = panel_cwu50::Variant::new_panel;
    uconsole::debug_log(variant == panel_cwu50::Variant::new_panel ? "panel: new table" : "panel: old table");

    size_t count = 0u;
    const auto *seq = panel_cwu50::initSequence(variant, count);
    for (size_t i = 0; i < count; ++i) {
        if (!seq[i].len) {
            delayMs(seq[i].data);
            continue;
        }
        if (!dcsWrite(seq[i].cmd, seq[i].data, seq[i].len == 2u)) {
            klog("[pectin:uconsole] panel init failed at entry %u (cmd 0x%02x)\n",
                 static_cast<unsigned>(i), seq[i].cmd);
            uconsole::debug_log("dsi: panel init entry failed");
            return false;
        }
    }
    if (!dcsWrite(dsi::kDcsSlpOut, 0u, false)) return false;
    delayMs(panel_cwu50::kSlpOutWaitMs);
    if (!dcsWrite(dsi::kDcsDisplayOn, 0u, false)) return false;
    delayMs(panel_cwu50::kDisplayOnWaitMs);
    /* DCS power mode: the working panel reads 0x18 or 0x1c. */
    logPanelRead("panel: pwr", 0x0au);
    logHex("dsi: intst1", g.host.rd32(dsi::kDsiIntSt1));
    return true;
}

struct BacklightBus {
    void set(bool high) noexcept { setPinLevel(uconsole::kBacklightPin, high); }
};

void applyBacklight(uint32_t level) noexcept {
    BacklightBus bus;
    void (*delay)(uint32_t) noexcept = delayUs;
    backlight::applyLevel(bus, level, g.backlight_ready, g.backlight_level, delay);
}

bool hostInit() noexcept {
    const auto &timing = panel_cwu50::kTiming;
    const auto video = dsi::videoTiming(timing);
    const auto pll = dsi::dphyPll(dsi::kXoscHz, 8ull * dsi::kByteClockHz);
    if (!pll.valid) return false;
    const auto &hs = dsi::hsfreqRange(static_cast<uint32_t>(pll.vco_hz / 1000000u));

    g.cfg.wr32(dsi::kCfgCfg, dsi::kCfgModeDsi);
    g.cfg.wr32(dsi::kCfgInte, dsi::kCfgInteDsiDma);

    g.host.wr32(dsi::kDsiPhyIfCfg, dsi::kDsiLanes - 1u);
    g.host.wr32(dsi::kDsiDpiCfgPol, 0u);
    g.host.wr32(dsi::kDsiGenVcid, 0u);
    g.host.wr32(dsi::kDsiDpiColorCoding, dsi::kDsiColorCodeRgb888);

    const uint32_t vid_mode = dsi::kDsiVidModeBurst |
                              dsi::kDsiVidModeLpHfpEn | dsi::kDsiVidModeLpHbpEn |
                              dsi::kDsiVidModeLpVactEn | dsi::kDsiVidModeLpVfpEn |
                              dsi::kDsiVidModeLpVbpEn | dsi::kDsiVidModeLpVsaEn;
    g.host.wr32(dsi::kDsiVidModeCfg, vid_mode);
    g.host.wr32(dsi::kDsiCmdModeCfg, 0u);
    g.host.wr32(dsi::kDsiPckhdlCfg, dsi::kDsiPckhdlBtaEn | dsi::kDsiPckhdlEotpTxEn);
    g.host.wr32(dsi::kDsiModeCfg, 1u);

    g.host.wr32(dsi::kDsiToCntCfg, video.to_cnt_cfg);
    g.host.wr32(dsi::kDsiBtaToCnt, video.bta_to_cnt);
    g.host.wr32(dsi::kDsiClkMgrCfg, video.clkmgr_cfg);
    g.host.wr32(dsi::kDsiVidPktSize, video.vid_pkt_size);
    g.host.wr32(dsi::kDsiVidNumChunks, 0u);
    g.host.wr32(dsi::kDsiVidNullSize, 0u);
    g.host.wr32(dsi::kDsiVidHsaTime, video.hsa_time);
    g.host.wr32(dsi::kDsiVidHbpTime, video.hbp_time);
    g.host.wr32(dsi::kDsiVidHlineTime, video.hline_time);
    g.host.wr32(dsi::kDsiVidVsaLines, video.vsa_lines);
    g.host.wr32(dsi::kDsiVidVbpLines, video.vbp_lines);
    g.host.wr32(dsi::kDsiVidVfpLines, video.vfp_lines);
    g.host.wr32(dsi::kDsiVidVactiveLines, video.vactive_lines);
    // Match rp1-dsi order: host registers first, then PHY PLL/reset, then timers/lock/start.
    dphyInit();

    g.host.wr32(dsi::kDsiPhyTmrLpclkCfg, hs.clk_lp2hs | (static_cast<uint32_t>(hs.clk_hs2lp) << 16));
    g.host.wr32(dsi::kDsiPhyTmrCfg, hs.data_lp2hs | (static_cast<uint32_t>(hs.data_hs2lp) << 16));
    g.host.wr32(dsi::kDsiDpiLpCmdTim, video.lp_cmd_time);

    if (!waitFor([]() noexcept { return (g.host.rd32(dsi::kDsiPhyStatus) & 1u) != 0u; }, 16384u, 10u)) {
        klog("[pectin:uconsole] DSI PLL lock timeout\n");
        uconsole::debug_log("dsi: pll lock timeout");
    }

    g.host.wr32(dsi::kDsiLpclkCtrl, 1u);
    g.host.wr32(dsi::kDsiPhyTstCtrl0, 0x2u);
    g.host.wr32(dsi::kDsiPwrUp, 1u);
    enableDpiClock();

    const uint32_t lane_mask = (1u << 4) | (1u << 7) | (1u << 9) | (1u << 11);
    if (!waitFor([]() noexcept {
            return (g.host.rd32(dsi::kDsiPhyStatus) & lane_mask) == lane_mask;
        }, 1024u, 10u)) {
        klog("[pectin:uconsole] DSI lane stop-state timeout (PHY_STATUS=0x%08x)\n",
             g.host.rd32(dsi::kDsiPhyStatus));
        uconsole::debug_log("dsi: lane timeout");
        return false;
    }
    return true;
}

bool dmaStart(uint64_t phys, uint32_t stride) noexcept {
    const auto d = dsi::dmaConfig(panel_cwu50::kTiming, stride);
    g.dma.wr32(dsi::kDmaVisibleArea, d.visible_area);
    g.dma.wr32(dsi::kDmaSyncWidth, d.sync_width);
    g.dma.wr32(dsi::kDmaBackPorch, d.back_porch);
    g.dma.wr32(dsi::kDmaFrontPorch, d.front_porch);
    g.dma.wr32(dsi::kDmaImask, d.imask);
    g.dma.wr32(dsi::kDmaOmask, d.omask);
    g.dma.wr32(dsi::kDmaShift, d.shift);
    g.dma.wr32(dsi::kDmaRgbsz, d.rgbsz);
    g.dma.wr32(dsi::kDmaQos, d.qos);
    g.dma.wr32(dsi::kDmaIrqFlags, 0xffffffffu);
    g.dma.wr32(dsi::kDmaIrqEn, d.irq_en);
    /* Match rp1-dsi: arm the DMA first, then supply STRIDE/address; the address
     * write is what starts the scanout. */
    g.dma.wr32(dsi::kDmaControl, d.control);
    platform::dsb_sy();
    const uint64_t addr = platform::phys_to_rp1_dma(phys);
    logHex("fb: phys", static_cast<uint32_t>(phys));
    logHex("fb: dma", static_cast<uint32_t>(addr));
    logHex("fb: dmahi", static_cast<uint32_t>(addr >> 32));
    g.dma.wr32(dsi::kDmaStride, stride);
    g.dma.wr32(dsi::kDmaAddrHigh, static_cast<uint32_t>(addr >> 32));
    g.dma.wr32(dsi::kDmaAddrLow, static_cast<uint32_t>(addr & 0xffffffffu));
    platform::dsb_sy();
    return true;
}

bool setupOutputPins() noexcept {
    configureOutputPin(uconsole::kBacklightPin, true);
    return true;
}

}  // namespace

bool init(uint64_t fb_phys, uint32_t stride_bytes) noexcept {
    if (g.ready) return true;
    if (g.initialized) return false;
    g.initialized = true;
    if (!fb_phys || stride_bytes < panel_cwu50::kWidth * 4u) {
        klog("[pectin:uconsole] invalid framebuffer for DSI\n");
        return false;
    }
    if (!mapBlocks()) {
        klog("[pectin:uconsole] RP1 DSI/GPIO blocks unavailable\n");
        uconsole::debug_log("dsi: map failed");
        return false;
    }
    g.fb_phys = fb_phys;
    g.stride = stride_bytes;
    logEnvironment();
    setupOutputPins();
    configureClocks();
    uconsole::debug_log("dsi: clocks ok");
    if (!hostInit()) {
        klog("[pectin:uconsole] DSI host init failed\n");
        uconsole::debug_log("dsi: host init failed");
        debug_blink(3u);
        return false;
    }
    uconsole::debug_log("dsi: host init ok");
    if (!panelInit()) {
        klog("[pectin:uconsole] panel init failed\n");
        uconsole::debug_log("dsi: panel init failed");
        debug_blink(5u);
        return false;
    }
    uconsole::debug_log("dsi: panel init ok");

    // Switch to video mode and start the DMA scanout.
    const uint32_t vid_mode = dsi::kDsiVidModeBurst |
                              dsi::kDsiVidModeLpHfpEn | dsi::kDsiVidModeLpHbpEn |
                              dsi::kDsiVidModeLpVactEn | dsi::kDsiVidModeLpVfpEn |
                              dsi::kDsiVidModeLpVbpEn | dsi::kDsiVidModeLpVsaEn;
    g.host.wr32(dsi::kDsiVidModeCfg, vid_mode);
    g.host.wr32(dsi::kDsiCmdModeCfg, 0u);
    g.host.wr32(dsi::kDsiModeCfg, 0u);
    dmaStart(fb_phys, stride_bytes);
    logHex("dma: ctrl", g.dma.rd32(dsi::kDmaControl));
    logHex("dma: status", g.dma.rd32(dsi::kDmaStatus));
    logHex("dma: addrhi", g.dma.rd32(dsi::kDmaAddrHigh));
    logHex("dma: addrlo", g.dma.rd32(dsi::kDmaAddrLow));
    logHex("dsi: physt2", g.host.rd32(dsi::kDsiPhyStatus));
    logHex("dsi: intst0", g.host.rd32(dsi::kDsiIntSt0));
    logHex("dsi: intst1", g.host.rd32(dsi::kDsiIntSt1));
    logHex("dsi: cmdst2", g.host.rd32(dsi::kDsiCmdPktStatus));
    logHex("dma: irqflags", g.dma.rd32(dsi::kDmaIrqFlags));
    applyBacklight(uconsole::kBacklightMaxLevel);
    g.ready = true;
    uconsole::debug_log("dsi: dma ok");
    klog("[pectin:uconsole] DSI panel online: %ux%u stride=%u fb=0x%llx, backlight=%u\n",
         panel_cwu50::kWidth, panel_cwu50::kHeight, stride_bytes,
         static_cast<unsigned long long>(fb_phys), uconsole::kBacklightDefaultLevel);
    return true;
}

void shutdown() noexcept {
    if (!g.initialized) return;
    if (g.ready) {
        applyBacklight(0u);
        g.host.wr32(dsi::kDsiModeCfg, 1u);
        g.host.wr32(dsi::kDsiLpclkCtrl, 2u);
        g.host.wr32(dsi::kDsiPwrUp, 0u);
        g.host.wr32(dsi::kDsiPhyRstz, 0u);
        g.dma.wr32(dsi::kDmaControl, 0u);
        g.ready = false;
    }
}

void set_backlight(uint32_t level) noexcept {
    if (!g.initialized) return;
    applyBacklight(level);
}

uint32_t backlight_level() noexcept { return g.backlight_level; }

void debug_blink(uint32_t count) noexcept {
    if (!g.host.valid() && !mapBlocks()) return;
    setupOutputPins();
    for (uint32_t i = 0; i < count; ++i) {
        applyBacklight(9u);
        delayMs(250u);
        applyBacklight(0u);
        delayMs(200u);
    }
}

bool present(uint64_t fb_phys, uint32_t stride_bytes) noexcept {
    if (!g.ready) return false;
    static bool logged = false;
    if (!logged) {
        logged = true;
        uconsole::debug_log("dsi: present called (ignored)");
        logHex("dsi: present lo", static_cast<uint32_t>(fb_phys));
        logHex("dsi: present hi", static_cast<uint32_t>(fb_phys >> 32));
        logHex("dsi: present str", stride_bytes);
        logHex("gpio: c8now", g.control.rd32(uconsole::kGpioCtrlOff(uconsole::kPanelResetPin)));
        logHex("gpio: p8now", g.pads.rd32(uconsole::kPadOff(uconsole::kPanelResetPin)));
        logHex("gpio: c9now", g.control.rd32(uconsole::kGpioCtrlOff(uconsole::kBacklightPin)));
        logHex("gpio: p9now", g.pads.rd32(uconsole::kPadOff(uconsole::kBacklightPin)));
        logHex("gpio: rionow", g.rio.rd32(uconsole::kRioOut));
        logHex("gpio: oenow", g.rio.rd32(uconsole::kRioOe));
    }
    /* Bring-up test: keep scanning the white diagnostic framebuffer instead of
     * switching to the compositor buffer. */
    (void)fb_phys;
    (void)stride_bytes;
    return true;
}

void wait_frame() noexcept {
    if (!g.ready) return;
    for (uint32_t i = 0u; i < 25u; ++i) {
        if (g.dma.rd32(dsi::kDmaIrqFlags) & dsi::kDmaIrqDmaReady) {
            g.dma.wr32(dsi::kDmaIrqFlags, dsi::kDmaIrqDmaReady);
            return;
        }
        kpi_IOSleep(1u);
    }
    g.dma.wr32(dsi::kDmaIrqFlags, dsi::kDmaIrqFrameStart);
}

bool bringup() noexcept {
    const uint32_t stride = (panel_cwu50::kWidth * 4u + 63u) & ~63u;
    const uint32_t frame_bytes = stride * panel_cwu50::kHeight;
    if (!g.fb.alloc(frame_bytes, 65536u)) {
        klog("[pectin:uconsole] framebuffer allocation failed (%u bytes)\n", frame_bytes);
        return false;
    }
    auto *pixels = g.fb.as<uint32_t>();
    constexpr uint32_t bars[8] = {
        0xffffffffu, // white
        0xffffff00u, // yellow
        0xff00ffffu, // cyan
        0xff00ff00u, // green
        0xffff00ffu, // magenta
        0xffff0000u, // red
        0xff0000ffu, // blue
        0xff000000u, // black
    };
    for (uint32_t y = 0; y < panel_cwu50::kHeight; ++y) {
        uint32_t *row = pixels + y * (stride / 4u);
        for (uint32_t x = 0; x < panel_cwu50::kWidth; ++x) {
            const uint32_t bar = (x * 8u) / panel_cwu50::kWidth;
            row[x] = bars[bar < 8u ? bar : 7u];
        }
    }
    cpu_cache_clean_inv(pixels, frame_bytes);
    platform::dsb_sy();
    return init(g.fb.phys, stride);
}

}  // namespace pectin::uconsole_display
