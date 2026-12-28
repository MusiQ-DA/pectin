#pragma once
/* RP1 DSI1 host, D-PHY, clock and DMA register definitions and pure timing
 * calculations for the ClockworkPi uConsole panel.
 *
 * The uConsole uses RP1 DSI1 with a 720x1280 RGB888 JD9365 (cwu50) panel in
 * 4-lane burst video mode. Verified register offsets and programming formulas
 * against raspberrypi/linux:
 *   - arch/arm64/boot/dts/broadcom/rp1.dtsi
 *   - drivers/gpu/drm/rp1/rp1-dsi/{rp1_dsi.c,rp1_dsi_dsi.c,rp1_dsi_dma.c}
 *   - drivers/clk/clk-rp1.c
 *   - the ClockworkPi clockworkpi-uconsole-cm5 overlay (working clock rates)
 *
 * Pure freestanding header: no kernel dependencies, host-testable.
 */

#include <stddef.h>
#include <stdint.h>

namespace pectin::dsi {

/* ---- RP1 block offsets relative to RP1 BAR1 ----------------------------- */
inline constexpr uint64_t kDsiDmaOffset = 0x130000ULL;
inline constexpr uint64_t kDsiHostOffset = 0x134000ULL;
inline constexpr uint64_t kMipiCfgOffset = 0x138000ULL;
inline constexpr uint64_t kClocksOffset = 0x018000ULL;

/* RP1 clock manager (offsets relative to kClocksOffset). */
inline constexpr uint32_t kClkMipi1CfgCtrl = 0x000d4u;
inline constexpr uint32_t kClkMipi1CfgDivInt = 0x000d8u;
inline constexpr uint32_t kClkMipi1CfgSel = 0x000e0u;
inline constexpr uint32_t kClkMipi1DpiCtrl = 0x4030u;
inline constexpr uint32_t kClkMipi1DpiDivInt = 0x4034u;
inline constexpr uint32_t kClkMipi1DpiDivFrac = 0x4038u;
inline constexpr uint32_t kClkMipi1DpiSel = 0x403cu;
inline constexpr uint32_t kClkCtrlEnable = 1u << 11;
inline constexpr uint32_t kClkCtrlAuxSrcShift = 5u;
inline constexpr uint32_t kClkCtrlAuxSrcMask = 0x1fu << kClkCtrlAuxSrcShift;
inline constexpr uint32_t kClkDivFracBits = 16u;

/* Verified on the reference uConsole (clk_summary). */
inline constexpr uint32_t kXoscHz = 50000000u;
inline constexpr uint32_t kPllSysHz = 200000000u;
inline constexpr uint32_t kMipiCfgHz = 50000000u;
inline constexpr uint32_t kMipiCfgDiv = 1u;
inline constexpr uint32_t kByteClockHz = 45833333u;
inline constexpr uint32_t kDpiClockHz = 61111240u;
inline constexpr uint32_t kDsiLanes = 4u;
inline constexpr uint32_t kDsiBpp = 24u;

/* ---- MIPI CFG block ----------------------------------------------------- */
inline constexpr uint32_t kCfgClk2Fc = 0x00u;
inline constexpr uint32_t kCfgCfg = 0x04u;
inline constexpr uint32_t kCfgTe = 0x08u;
inline constexpr uint32_t kCfgDphyMonitor = 0x10u;
inline constexpr uint32_t kCfgDphyCtrl0 = 0x14u;
inline constexpr uint32_t kCfgDphyCtrl1 = 0x18u;
inline constexpr uint32_t kCfgDphyCtrl2 = 0x1cu;
inline constexpr uint32_t kCfgDphyCtrl3 = 0x20u;
inline constexpr uint32_t kCfgDphyCtrl4 = 0x24u;
inline constexpr uint32_t kCfgIntr = 0x28u;
inline constexpr uint32_t kCfgInte = 0x2cu;
inline constexpr uint32_t kCfgIntf = 0x30u;
inline constexpr uint32_t kCfgInts = 0x34u;
inline constexpr uint32_t kCfgBlockId = 0x38u;
inline constexpr uint32_t kCfgInstanceId = 0x3cu;
inline constexpr uint32_t kCfgRstseqAuto = 0x40u;
inline constexpr uint32_t kCfgRstseqParallel = 0x44u;
inline constexpr uint32_t kCfgRstseqCtrl = 0x48u;
inline constexpr uint32_t kCfgRstseqTrig = 0x4cu;
inline constexpr uint32_t kCfgRstseqDone = 0x50u;
inline constexpr uint32_t kCfgDftss = 0x54u;
inline constexpr uint32_t kCfgModeDsi = 0u;
inline constexpr uint32_t kCfgInteDsiDma = 1u << 1;

/* ---- DSI host (Synopsys DesignWare MIPI DSI) --------------------------- */
inline constexpr uint32_t kDsiPwrUp = 0x004u;
inline constexpr uint32_t kDsiClkMgrCfg = 0x008u;
inline constexpr uint32_t kDsiDpiVcid = 0x00cu;
inline constexpr uint32_t kDsiDpiColorCoding = 0x010u;
inline constexpr uint32_t kDsiDpiCfgPol = 0x014u;
inline constexpr uint32_t kDsiDpiLpCmdTim = 0x018u;
inline constexpr uint32_t kDsiPckhdlCfg = 0x02cu;
inline constexpr uint32_t kDsiGenVcid = 0x030u;
inline constexpr uint32_t kDsiModeCfg = 0x034u;
inline constexpr uint32_t kDsiVidModeCfg = 0x038u;
inline constexpr uint32_t kDsiVidPktSize = 0x03cu;
inline constexpr uint32_t kDsiVidNumChunks = 0x040u;
inline constexpr uint32_t kDsiVidNullSize = 0x044u;
inline constexpr uint32_t kDsiVidHsaTime = 0x048u;
inline constexpr uint32_t kDsiVidHbpTime = 0x04cu;
inline constexpr uint32_t kDsiVidHlineTime = 0x050u;
inline constexpr uint32_t kDsiVidVsaLines = 0x054u;
inline constexpr uint32_t kDsiVidVbpLines = 0x058u;
inline constexpr uint32_t kDsiVidVfpLines = 0x05cu;
inline constexpr uint32_t kDsiVidVactiveLines = 0x060u;
inline constexpr uint32_t kDsiCmdModeCfg = 0x068u;
inline constexpr uint32_t kDsiGenHdr = 0x06cu;
inline constexpr uint32_t kDsiGenPldData = 0x070u;
inline constexpr uint32_t kDsiCmdPktStatus = 0x074u;
inline constexpr uint32_t kDsiToCntCfg = 0x078u;
inline constexpr uint32_t kDsiBtaToCnt = 0x08cu;
inline constexpr uint32_t kDsiLpclkCtrl = 0x094u;
inline constexpr uint32_t kDsiPhyTmrLpclkCfg = 0x098u;
inline constexpr uint32_t kDsiPhyTmrCfg = 0x09cu;
inline constexpr uint32_t kDsiPhyRstz = 0x0a0u;
inline constexpr uint32_t kDsiPhyIfCfg = 0x0a4u;
inline constexpr uint32_t kDsiPhyStatus = 0x0b0u;
inline constexpr uint32_t kDsiPhyTstCtrl0 = 0x0b4u;
inline constexpr uint32_t kDsiPhyTstCtrl1 = 0x0b8u;
inline constexpr uint32_t kDsiIntSt0 = 0x0bcu;
inline constexpr uint32_t kDsiIntSt1 = 0x0c0u;
inline constexpr uint32_t kDsiIntMask0Cfg = 0x0c4u;
inline constexpr uint32_t kDsiIntMask1Cfg = 0x0c8u;

inline constexpr uint32_t kDsiPckhdlEotpTxEn = 1u << 0;
inline constexpr uint32_t kDsiPckhdlBtaEn = 1u << 2;
inline constexpr uint32_t kDsiVidModeLpCmdEn = 1u << 15;
inline constexpr uint32_t kDsiVidModeBurst = 2u;
inline constexpr uint32_t kDsiVidModeLpVsaEn = 1u << 8;
inline constexpr uint32_t kDsiVidModeLpVbpEn = 1u << 9;
inline constexpr uint32_t kDsiVidModeLpVfpEn = 1u << 10;
inline constexpr uint32_t kDsiVidModeLpVactEn = 1u << 11;
inline constexpr uint32_t kDsiVidModeLpHbpEn = 1u << 12;
inline constexpr uint32_t kDsiVidModeLpHfpEn = 1u << 13;
inline constexpr uint32_t kDsiCmdModeAllLp = 0x10f7f00u;
inline constexpr uint32_t kDsiColorCodeRgb888 = 0x005u;
inline constexpr uint32_t kDsiPhyRstzShutdownz = 1u << 0;
inline constexpr uint32_t kDsiPhyRstzRstz = 1u << 1;
inline constexpr uint32_t kDsiPhyRstzEnableClk = 1u << 2;
inline constexpr uint32_t kDsiPhyRstzForcePll = 1u << 3;

/* D-PHY test-bus codes (register addresses inside the PHY test space). */
inline constexpr uint8_t kDphyPllBiasOffset = 0x10u;
inline constexpr uint8_t kDphyPllChargePumpOffset = 0x11u;
inline constexpr uint8_t kDphyPllLpfOffset = 0x12u;
inline constexpr uint8_t kDphyPllInputDivOffset = 0x17u;
inline constexpr uint8_t kDphyPllLoopDivOffset = 0x18u;
inline constexpr uint8_t kDphyPllDivCtrlOffset = 0x19u;
inline constexpr uint8_t kDphyClkPnSwap = 0x35u;
inline constexpr uint8_t kDphyD0PnSwap = 0x45u;
inline constexpr uint8_t kDphyD1PnSwap = 0x55u;
inline constexpr uint8_t kDphyD2PnSwap = 0x85u;
inline constexpr uint8_t kDphyD3PnSwap = 0x95u;
inline constexpr uint8_t kDphyHsRxCtrlLane0 = 0x44u;

/* ---- DSI DMA (ArgonDPI) ------------------------------------------------- */
inline constexpr uint32_t kDmaControl = 0x00u;
inline constexpr uint32_t kDmaIrqEn = 0x04u;
inline constexpr uint32_t kDmaIrqFlags = 0x08u;
inline constexpr uint32_t kDmaQos = 0x0cu;
inline constexpr uint32_t kDmaAddrLow = 0x10u;
inline constexpr uint32_t kDmaStride = 0x14u;
inline constexpr uint32_t kDmaVisibleArea = 0x18u;
inline constexpr uint32_t kDmaSyncWidth = 0x1cu;
inline constexpr uint32_t kDmaBackPorch = 0x20u;
inline constexpr uint32_t kDmaFrontPorch = 0x24u;
inline constexpr uint32_t kDmaShift = 0x28u;
inline constexpr uint32_t kDmaImask = 0x2cu;
inline constexpr uint32_t kDmaOmask = 0x30u;
inline constexpr uint32_t kDmaRgbsz = 0x34u;
inline constexpr uint32_t kDmaPanics = 0x38u;
inline constexpr uint32_t kDmaStatus = 0x3cu;
inline constexpr uint32_t kDmaAddrHigh = 0x40u;

inline constexpr uint32_t kDmaControlArm = 1u << 0;
inline constexpr uint32_t kDmaControlAutoRepeat = 1u << 1;
inline constexpr uint32_t kDmaControlHighWaterShift = 3u;
inline constexpr uint32_t kDmaControlHbpEn = 1u << 17;
inline constexpr uint32_t kDmaControlHfpEn = 1u << 18;
inline constexpr uint32_t kDmaControlVbpEn = 1u << 19;
inline constexpr uint32_t kDmaControlVfpEn = 1u << 20;
inline constexpr uint32_t kDmaControlHsyncEn = 1u << 21;
inline constexpr uint32_t kDmaControlVsyncEn = 1u << 22;
inline constexpr uint32_t kDmaIrqDmaReady = 1u << 0;
inline constexpr uint32_t kDmaIrqUnderflow = 1u << 1;
inline constexpr uint32_t kDmaIrqFrameStart = 1u << 2;
inline constexpr uint32_t kDmaIrqAfifoEmpty = 1u << 3;

/* ---- Panel timing ------------------------------------------------------- */
struct PanelTiming {
    uint32_t width;
    uint32_t height;
    uint32_t hsync_start;
    uint32_t hsync_end;
    uint32_t htotal;
    uint32_t vsync_start;
    uint32_t vsync_end;
    uint32_t vtotal;
    uint32_t pclk_hz;
};

/* ClockworkPi uConsole cwu50 mode; pclk matches the verified overlay/DPI rate. */
inline constexpr PanelTiming kCwu50Timing = {
    720u, 1280u,
    750u, 765u, 780u,
    1288u, 1290u, 1306u,
    kDpiClockHz,
};

inline constexpr uint32_t refreshMilliHz(const PanelTiming &t) noexcept {
    const uint64_t total = static_cast<uint64_t>(t.htotal) * t.vtotal;
    return total ? static_cast<uint32_t>((static_cast<uint64_t>(t.pclk_hz) * 1000u) / total) : 0u;
}

/* The same frame as seen by macOS when the picture is turned on its way to the
 * panel: rows are the panel's columns. Clock and refresh rate do not change. */
inline constexpr PanelTiming turnedTiming(const PanelTiming &t) noexcept {
    return {t.height, t.width, t.vsync_start, t.vsync_end, t.vtotal,
            t.hsync_start, t.hsync_end, t.htotal, t.pclk_hz};
}

/* DSI byte clock from pixel clock, bpp and lane count. */
inline constexpr uint32_t byteClockHz(uint32_t pclk_hz, uint32_t bpp = kDsiBpp,
                                      uint32_t lanes = kDsiLanes) noexcept {
    if (!lanes) return 0u;
    uint64_t hz = (static_cast<uint64_t>(bpp) * pclk_hz) / (8u * lanes);
    if (hz < 10000000ull) hz = 10000000ull;
    if (hz > 187500000ull) hz = 187500000ull;
    return static_cast<uint32_t>(hz);
}

/* RP1 clock divider: fixed-point 16.16; frac register holds bits 31:16. */
struct ClockDivider {
    uint32_t fixed = 0u;     /* 16.16 divider */
    uint32_t div_int = 0u;
    uint32_t div_frac_reg = 0u;
    uint32_t actual_hz = 0u;
};

inline constexpr ClockDivider clockDivider(uint32_t parent_hz, uint32_t target_hz) noexcept {
    ClockDivider d{};
    if (!parent_hz || !target_hz) return d;
    const uint64_t scaled = (static_cast<uint64_t>(parent_hz) << kClkDivFracBits);
    const uint64_t fixed = (scaled + target_hz / 2u) / target_hz;
    if (!fixed || fixed > 0xffffffffull) return d;
    d.fixed = static_cast<uint32_t>(fixed);
    d.div_int = d.fixed >> kClkDivFracBits;
    d.div_frac_reg = (d.fixed & 0xffffu) << (32u - kClkDivFracBits);
    d.actual_hz = static_cast<uint32_t>((scaled + d.fixed / 2u) / d.fixed);
    return d;
}

/* ---- D-PHY PLL ---------------------------------------------------------- */
struct DphyPll {
    bool valid = false;
    uint32_t m = 0u;   /* even multiplier, 2..300 */
    uint32_t n = 0u;   /* reference divider, 1..100 */
    uint64_t vco_hz = 0u;
    uint64_t error_hz = 0u;
};

inline constexpr DphyPll dphyPll(uint32_t ref_hz, uint64_t target_vco_hz) noexcept {
    DphyPll out{};
    if (!ref_hz || !target_vco_hz) return out;
    constexpr uint32_t kRefDivnMax = 40000000u;
    constexpr uint32_t kRefDivnMin = 5000000u;
    uint64_t best_err = target_vco_hz;
    for (uint32_t n = 1u + ref_hz / kRefDivnMax;
         n * kRefDivnMin <= ref_hz && n < 100u; ++n) {
        const uint64_t num = static_cast<uint64_t>(n) * target_vco_hz;
        const uint64_t den = 2ull * ref_hz;
        const uint32_t half_m = static_cast<uint32_t>((num + den / 2u) / den);
        if (half_m >= 150u) continue;
        const uint32_t m = 2u * half_m;
        const uint64_t f = (static_cast<uint64_t>(m) * ref_hz) / n;
        const uint64_t err = f > target_vco_hz ? f - target_vco_hz : target_vco_hz - f;
        if (err < best_err) {
            best_err = err;
            out.n = n;
            out.m = m;
            out.vco_hz = f;
            out.error_hz = err;
            if (err == 0u) break;
        }
    }
    out.valid = out.m != 0u && 64u * best_err < target_vco_hz;
    if (!out.valid) out = {};
    return out;
}

struct HsFreqRange {
    uint16_t mhz_max;
    uint8_t hsfreqrange;
    uint8_t clk_lp2hs;
    uint8_t clk_hs2lp;
    uint8_t data_lp2hs;
    uint8_t data_hs2lp;
};

/* Table A-3 of the Synopsys D-PHY databook, as used by rp1-dsi. */
inline constexpr HsFreqRange kHsFreqTable[] = {
    {  89u, 0b000000u, 32u, 20u, 26u, 13u },
    {  99u, 0b010000u, 35u, 23u, 28u, 14u },
    { 109u, 0b100000u, 32u, 22u, 26u, 13u },
    { 129u, 0b000001u, 31u, 20u, 27u, 13u },
    { 139u, 0b010001u, 33u, 22u, 26u, 14u },
    { 149u, 0b100001u, 33u, 21u, 26u, 14u },
    { 169u, 0b000010u, 32u, 20u, 27u, 13u },
    { 179u, 0b010010u, 36u, 23u, 30u, 15u },
    { 199u, 0b100010u, 40u, 22u, 33u, 15u },
    { 219u, 0b000011u, 40u, 22u, 33u, 15u },
    { 239u, 0b010011u, 44u, 24u, 36u, 16u },
    { 249u, 0b100011u, 48u, 24u, 38u, 17u },
    { 269u, 0b000100u, 48u, 24u, 38u, 17u },
    { 299u, 0b010100u, 50u, 27u, 41u, 18u },
    { 329u, 0b000101u, 56u, 28u, 45u, 18u },
    { 359u, 0b010101u, 59u, 28u, 48u, 19u },
    { 399u, 0b100101u, 61u, 30u, 50u, 20u },
    { 449u, 0b000110u, 67u, 31u, 55u, 21u },
    { 499u, 0b010110u, 73u, 31u, 59u, 22u },
    { 549u, 0b000111u, 79u, 36u, 63u, 24u },
    { 599u, 0b010111u, 83u, 37u, 68u, 25u },
    { 649u, 0b001000u, 90u, 38u, 73u, 27u },
    { 699u, 0b011000u, 95u, 40u, 77u, 28u },
    { 749u, 0b001001u, 102u, 40u, 84u, 28u },
    { 799u, 0b011001u, 106u, 42u, 87u, 30u },
    { 849u, 0b101001u, 113u, 44u, 93u, 31u },
    { 899u, 0b111001u, 118u, 47u, 98u, 32u },
    { 949u, 0b001010u, 124u, 47u, 102u, 34u },
    { 999u, 0b011010u, 130u, 49u, 107u, 35u },
    {1049u, 0b101010u, 135u, 51u, 111u, 37u },
    {1099u, 0b111010u, 139u, 51u, 114u, 38u },
    {1149u, 0b001011u, 146u, 54u, 120u, 40u },
    {1199u, 0b011011u, 153u, 57u, 125u, 41u },
    {1249u, 0b101011u, 158u, 58u, 130u, 42u },
    {1299u, 0b111011u, 163u, 58u, 135u, 44u },
    {1349u, 0b001100u, 168u, 60u, 140u, 45u },
    {1399u, 0b011100u, 172u, 64u, 144u, 47u },
    {1449u, 0b101100u, 176u, 65u, 148u, 48u },
    {1500u, 0b111100u, 181u, 66u, 153u, 50u },
};
inline constexpr size_t kHsFreqCount = sizeof(kHsFreqTable) / sizeof(kHsFreqTable[0]);

inline constexpr const HsFreqRange &hsfreqRange(uint32_t vco_mhz) noexcept {
    size_t i = 0u;
    for (; i + 1u < kHsFreqCount; ++i) {
        if (vco_mhz <= kHsFreqTable[i].mhz_max) break;
    }
    return kHsFreqTable[i];
}

/* ---- DSI video mode timing registers ----------------------------------- */
struct VideoTiming {
    uint32_t vid_pkt_size;
    uint32_t hsa_time;
    uint32_t hbp_time;
    uint32_t hline_time;
    uint32_t vsa_lines;
    uint32_t vbp_lines;
    uint32_t vfp_lines;
    uint32_t vactive_lines;
    uint32_t lp_cmd_time;
    uint32_t to_cnt_cfg;
    uint32_t bta_to_cnt;
    uint32_t clkmgr_cfg;
};

inline constexpr VideoTiming videoTiming(const PanelTiming &t,
                                         uint32_t bpp = kDsiBpp,
                                         uint32_t lanes = kDsiLanes) noexcept {
    VideoTiming v{};
    const uint32_t denom = 8u * lanes;
    if (!denom) return v;
    v.vid_pkt_size = t.width;
    v.hsa_time = static_cast<uint32_t>((static_cast<uint64_t>(bpp) * (t.hsync_end - t.hsync_start)) / denom);
    v.hbp_time = static_cast<uint32_t>((static_cast<uint64_t>(bpp) * (t.htotal - t.hsync_end)) / denom);
    v.hline_time = static_cast<uint32_t>((static_cast<uint64_t>(bpp) * t.htotal) / denom);
    v.vsa_lines = t.vsync_end - t.vsync_start;
    v.vbp_lines = t.vtotal - t.vsync_end;
    v.vfp_lines = t.vsync_start - t.height;
    v.vactive_lines = t.height;
    uint32_t timeout = static_cast<uint32_t>((static_cast<uint64_t>(bpp) * t.htotal * t.height) /
                                             (7u * 0x50u * lanes));
    if (timeout > 0xffffu) timeout = 0u;
    v.to_cnt_cfg = (timeout << 16) | 0x40u;
    v.bta_to_cnt = 0xd00u;
    const uint32_t byte_clock = byteClockHz(t.pclk_hz, bpp, lanes);
    uint32_t clkdiv = 1u + byte_clock / 20000000u;
    if (clkdiv < 2u) clkdiv = 2u;
    v.clkmgr_cfg = (0x50u << 8) | clkdiv;
    uint32_t cmdtim = t.htotal;
    // Burst + sync pulses on this panel; Linux subtracts the sync width for
    // SYNC_PULSE mode. The panel flags include SYNC_PULSE.
    cmdtim -= t.hsync_end - t.hsync_start;
    uint32_t bytes = static_cast<uint32_t>((static_cast<uint64_t>(bpp) * cmdtim - 64u) / denom);
    const HsFreqRange &hs = hsfreqRange(static_cast<uint32_t>((8ull * byte_clock) / 1000000ull));
    if (bytes > hs.data_hs2lp) bytes -= hs.data_hs2lp; else bytes = 0u;
    if (bytes > hs.data_lp2hs) bytes -= hs.data_lp2hs; else bytes = 0u;
    if (bytes / clkdiv > 24u) bytes = bytes / clkdiv - 24u; else bytes = 0u;
    v.lp_cmd_time = (bytes >> 4) << 16;
    return v;
}

/* ---- DSI DMA configuration --------------------------------------------- */
struct DmaConfig {
    uint32_t visible_area;
    uint32_t sync_width;
    uint32_t back_porch;
    uint32_t front_porch;
    uint32_t imask;
    uint32_t omask;
    uint32_t shift;
    uint32_t rgbsz;
    uint32_t qos;
    uint32_t control;
    uint32_t irq_en;
};

inline constexpr uint32_t field(uint32_t value, uint32_t shift, uint32_t width = 12u) noexcept {
    const uint32_t mask = (1u << width) - 1u;
    return (value & mask) << shift;
}

inline constexpr DmaConfig dmaConfig(const PanelTiming &t, uint32_t stride_bytes = 2880u) noexcept {
    (void)stride_bytes; // stride is written separately by the driver.
    DmaConfig d{};
    d.visible_area = field(t.height - 1u, 0u) | field(t.width - 1u, 16u);
    d.sync_width = field(t.vsync_end - t.vsync_start - 1u, 0u) |
                   field(t.hsync_end - t.hsync_start - 1u, 16u);
    d.back_porch = field(t.vtotal - t.vsync_start - 1u, 0u) |
                   field(t.htotal - t.hsync_start - 1u, 16u);
    d.front_porch = field(t.vsync_start - t.height - 1u, 0u) |
                    field(t.hsync_start - t.width - 1u, 16u);
    d.imask = (0x3fcu << 0) | (0x3fcu << 10) | (0x3fcu << 20);
    d.omask = (0x3fcu << 0) | (0x3fcu << 10) | (0x3fcu << 20);
    d.shift = (23u << 0) | (15u << 5) | (7u << 10) |
              (23u << 15) | (15u << 20) | (7u << 25);
    d.rgbsz = 3u << 16; // 32-bit input raster, 4 bytes per pixel
    d.qos = (0u << 0) | (0xbu << 4) | (0x2u << 8) | (0x8u << 12) | (0x7u << 16);
    d.control = kDmaControlArm | kDmaControlAutoRepeat |
                (448u << kDmaControlHighWaterShift) |
                kDmaControlHbpEn | kDmaControlHfpEn | kDmaControlVbpEn |
                kDmaControlVfpEn | kDmaControlHsyncEn | kDmaControlVsyncEn;
    d.irq_en = kDmaIrqDmaReady | kDmaIrqUnderflow | kDmaIrqFrameStart |
               kDmaIrqAfifoEmpty | (4095u << 16);
    return d;
}

/* ---- DSI panel DCS commands -------------------------------------------- */
inline constexpr uint8_t kDcsNop = 0x00u;
inline constexpr uint8_t kDcsSlpOut = 0x11u;
inline constexpr uint8_t kDcsDisplayOff = 0x28u;
inline constexpr uint8_t kDcsDisplayOn = 0x29u;
inline constexpr uint8_t kDcsEnterSleep = 0x10u;
inline constexpr uint8_t kDcsSetTearOn = 0x35u;
inline constexpr uint8_t kDcsSetTearOff = 0x34u;

/* Panel variant detection: DCS register 0x04 reads 0x39 on the new panel. */
inline constexpr uint8_t kPanelIdRegister = 0x04u;
inline constexpr uint8_t kNewPanelId = 0x39u;
inline constexpr bool isNewPanel(uint8_t id) noexcept { return id == kNewPanelId; }

}  // namespace pectin::dsi
