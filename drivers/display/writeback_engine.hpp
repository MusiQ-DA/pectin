// SPDX-License-Identifier: MIT
#pragma once

// Included once by display_bcm2712.cpp, inside its unnamed namespace: it shares the HVS mapping and
// the display interrupt controller, which only one owner may set up.

struct WritebackResult {
    bool ok;
    bool interrupt;   // false: finished, but found by looking
    uint32_t us;
    uint32_t control; // of the MOP, before a frame that failed was aborted
};

// Runs one composition at a time for one caller. On the uConsole nothing else uses the HVS.
struct WritebackEngine {
    // A frame of 1280x720 takes 4.4 ms. While four cores copied memory it took up to 190 ms and stood still for
    // 30 ms, but it went on. A late frame is better than none, so give up only on a block that has stopped.
    static constexpr uint32_t still_us = 300000u, limit_us = 1000000u, look_us = 5000u;

    MmioRegion mop{};
    bool interrupts = false;
    uint32_t done = 0u;

    static void irq_handler(OSObject *, void *, IOService *, int) noexcept;
    bool start(uint32_t &version) noexcept;
    WritebackResult run(const writeback::List &list, writeback::Size desktop, writeback::Target target) noexcept;

private:
    void wait(uint32_t us) noexcept;
};
WritebackEngine g_writeback{};

void WritebackEngine::irq_handler(OSObject *, void *, IOService *, int) noexcept {
    const uint32_t raw = g_hvs_intc.rd32(kL2CpuStatus);
    if (const uint32_t stray = raw & ~writeback::interrupt) {
        g_hvs_intc.wr32(kL2CpuMaskSet, stray);
        g_hvs_intc.wr32(kL2CpuClear, stray);
    }
    if (!(raw & writeback::interrupt)) return;
    auto &e = g_writeback;
    // The block holds its request until the enable bit is gone. Read back before clearing the latch.
    e.mop.wr32(writeback::reg::control, writeback::quiet_word(e.mop.rd32(writeback::reg::control)));
    (void)e.mop.rd32(writeback::reg::control);
    g_hvs_intc.wr32(kL2CpuClear, writeback::interrupt);
    __atomic_store_n(&e.done, 1u, __ATOMIC_RELEASE);
    kpi_thread_wakeup_prim(&e.done, false, kThreadAwakened);
}

[[gnu::cold, clang::minsize]] bool WritebackEngine::start(uint32_t &version) noexcept {
    // Without a monitor the firmware leaves the HVS alone, and possibly its clock at idle speed. Linux
    // asks for at least 500 MHz and enables the clock. The HDMI driver uses the maximum, and so do we.
    uint32_t before = 0u, maximum = 0u, now = 0u;
    (void)mbox::get_clock_rate(mbox::kClkDisp, &before);
    const bool set = mbox::get_max_clock_rate(mbox::kClkDisp, &maximum) && maximum &&
                     mbox::set_clock_rate(mbox::kClkDisp, maximum, 0u, &now) &&
                     mbox::set_clock_state(mbox::kClkDisp, 1u);
    klog("[pectin:uconsole] HVS clock: %u -> %u Hz (max %u, %s)\n", before, now, maximum, set ? "on" : "not set");
    // A clock that already runs is enough to try. Registers without one can hang the bus.
    if (!set && !before) return false;

    if (!g_hvs.valid() && !g_hvs.map(kHvs6PhysBase, kHvs6MmioSize)) return false;
    if (!mop.valid() && !mop.map(writeback::mop_base, writeback::mop_bytes)) return false;
    version = g_hvs.rd32(0u);
    const uint32_t stepping = version & 0xffu;
    if (stepping != 0x53u && stepping != 0x54u) return false;
    g_hvs_d0 = stepping == 0x54u;
    if (!writeback::stop(g_hvs, mop, g_hvs_d0, []() noexcept { udelay(100u); })) return false;
    writeback::prepare(g_hvs, g_hvs_d0);
    if (interrupts) quiet_l2_intc(g_hvs_intc);   // after a sleep. run() unmasks its own line
    else
        interrupts = register_l2_intc("/arm-io/hvs-intc", kHvsIntcPhys, kHvsIntId, writeback::interrupt,
                                      irq_handler, g_hvs_intc);
    return interrupts;
}

void WritebackEngine::wait(uint32_t us) noexcept {
    uint64_t now = 0u, delta = 0u;
    kpi_clock_get_uptime(&now);
    kpi_nanoseconds_to_absolutetime(us * 1000ull, &delta);
    if (kpi_assert_wait_deadline(&done, kThreadUnint, now + delta) != kThreadWaiting) return;
    // It may have come before the wait was in place. Then wake this thread like the handler does.
    if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) kpi_thread_wakeup_prim(&done, false, kThreadAwakened);
    (void)kpi_thread_block(nullptr);
}

WritebackResult WritebackEngine::run(const writeback::List &list, writeback::Size desktop,
                                     writeback::Target target) noexcept {
    const auto pause = []() noexcept { udelay(100u); };
    const auto busy = [this]() noexcept { return (mop.rd32(writeback::reg::control) & writeback::bit::busy) != 0u; };
    WritebackResult result{};
    // Still busy after an abort: never give it a second target.
    if (!writeback::valid(target, desktop) || (busy() && !writeback::stop(g_hvs, mop, g_hvs_d0, pause))) {
        result.control = mop.rd32(writeback::reg::control);
        return result;
    }
    g_hvs_intc.wr32(kL2CpuClear, writeback::interrupt);
    __atomic_store_n(&done, 0u, __ATOMIC_RELEASE);
    g_hvs_intc.wr32(kL2CpuMaskClear, writeback::interrupt);
    const uint64_t begin = now_usec();
    writeback::start(g_hvs, mop, g_hvs_d0, list_base(false), list, desktop, target, platform::dsb_sy);

    // The interrupt ends the wait. Look at the block now and then as well, so that a lost interrupt
    // delays a frame instead of dropping it.
    bool finished = false;
    uint64_t moved = begin;
    uint32_t line = ~0u;
    while (!finished && now_usec() - moved < still_us && now_usec() - begin < limit_us) {
        wait(look_us);
        if (const uint32_t at = mop.rd32(writeback::reg::progress); at != line) {
            line = at;
            moved = now_usec();
        }
        result.interrupt = __atomic_load_n(&done, __ATOMIC_ACQUIRE) != 0u;
        // The busy bit means nothing right after the start.
        finished = result.interrupt || (now_usec() - begin >= look_us && !busy());
    }
    // The interrupt announces an idle block. Let the busy bit follow before the buffer is shown.
    for (unsigned i = 0; finished && busy(); ++i) {
        if (i == 100u) finished = false;
        else udelay(10u);
    }
    result.us = static_cast<uint32_t>(now_usec() - begin);
    result.control = mop.rd32(writeback::reg::control);
    result.ok = finished;
    if (!result.interrupt) {
        g_hvs_intc.wr32(kL2CpuMaskSet, writeback::interrupt);
        mop.wr32(writeback::reg::control, writeback::quiet_word(result.control));
    }
    if (!finished) (void)writeback::stop(g_hvs, mop, g_hvs_d0, pause);
    platform::dsb_sy();
    return result;
}
