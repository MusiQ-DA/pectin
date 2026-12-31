// SPDX-License-Identifier: MIT
#pragma once

// Included once by display_bcm2712.cpp, inside its unnamed namespace, after the display state and
// the cursor's memory. The register work is in writeback_engine.hpp, the geometry in writeback.hpp.

int sleep_locked(IOLock *lock, void *event, uint32_t ms) noexcept {
    uint64_t now = 0u, delta = 0u;
    kpi_clock_get_uptime(&now);
    kpi_nanoseconds_to_absolutetime(ms * 1000000ull, &delta);
    return kpi_IOLockSleepDeadline(lock, event, now + delta, kThreadUnint);
}

// No write-back reads the buffer that the last flip left behind. WindowServer may draw into it.
void release_back_buffer_locked(DisplayState &d, bool shown) noexcept {
    if (!d.scan_pending) return;
    d.scan_stats.settle(shown);
    d.scan_pending = false;
    kpi_thread_wakeup_prim(&d.scan_pending, false, kThreadAwakened);
}

writeback::List scene_locked(DisplayState &d) noexcept {
    return writeback::compose({d.hvs_primary, d.scan_layout, d.desktop_area, d.pointer, d.cursor_memory.phys,
                               kDesktopSize, filter_address(false)}, writeback::panel_turn);
}

void light_up_locked() noexcept {
    if (!g_composer.unlit) return;
    g_composer.unlit = false;
    brightness::set_blanked(false);
}

/* The only user of the HVS, the MOP and the panel's DMA address once the display is registered.
 * Flips of the desktop and changes of the cursor only leave a request. One frame of the panel
 * shows all requests that came before its composition began. */
void compose_thread(void *) {
    auto &d = g_primary;
    auto &c = g_composer;
    kpi_IOLockLock(d.fb_lock);
    for (;;) {
        while (c.asleep) {
            release_back_buffer_locked(d, false);
            c.parked = true;
            kpi_IOLockWakeup(d.fb_lock, &c.parked, false);
            (void)kpi_IOLockSleep(d.fb_lock, &c.asleep, kThreadUnint);
            c.parked = false;
        }
        while (!c.requests.picture && !c.asleep) {
            if (c.unlit) {
                if (kpi_IOLockSleepDeadline(d.fb_lock, &c.requests, c.unlit_until, kThreadUnint) == kThreadTimedOut)
                    light_up_locked();
            } else if (d.scan_owner || d.blanked) {
                (void)kpi_IOLockSleep(d.fb_lock, &c.requests, kThreadUnint);
            } else if (sleep_locked(d.fb_lock, &c.requests, 100u) == kThreadTimedOut) {
                // Before WindowServer flips, whoever draws in the boot framebuffer does not say so.
                c.requests.add(false);
            }
        }
        if (c.asleep) continue;
        if (!c.outputs.writable()) {
            kpi_IOLockUnlock(d.fb_lock);
            const bool taken = uconsole_display::wait_frame();
            kpi_IOLockLock(d.fb_lock);
            if (!taken) {
                // The panel's DMA has stopped. It may still hold the old address, so write neither
                // buffer. WindowServer goes on without a picture.
                release_back_buffer_locked(d, false);
                ++c.failed;
                continue;
            }
            c.outputs.taken();
        }

        // From here on the desktop is read from the front buffer, and the other one is free.
        if (c.requests.take().pointer_image) upload_pointer(d);
        const auto list = scene_locked(d);
        uint64_t now = 0u;
        kpi_clock_get_uptime(&now);
        const bool redrawn = c.unlit && (d.scan_stats.armed != c.unlit_flips || now >= c.unlit_until);
        release_back_buffer_locked(d, true);
        kpi_IOLockUnlock(d.fb_lock);

        const auto &target = c.buffers[c.outputs.back()];
        const auto result = g_writeback.run(list, kDesktopSize, {target.phys, kPanelStride});
        c.failures.record(result.ok);
        if (result.ok) {
            (void)uconsole_display::present(target.phys, kPanelStride);
            c.outputs.shown();
            ++c.frames;
            if (redrawn && uconsole_display::wait_frame()) c.outputs.taken();
            kpi_IOLockLock(d.fb_lock);
            if (redrawn) light_up_locked();
            continue;
        }

        // The panel keeps showing the last good frame.
        ++c.failed;
        klog("[pectin:uconsole] composition failed (%u so far): MOP control 0x%08x after %u us\n",
             c.failed, result.control, result.us);
        kpi_IOLockLock(d.fb_lock);
        light_up_locked();
        c.requests.add(false);
        if (c.failures.rest()) {
            c.resting = true;
            release_back_buffer_locked(d, false);
            (void)sleep_locked(d.fb_lock, &c.resting, 1000u);
            c.resting = false;
        }
    }
}

bool g_panel_off = false;   // only panel_setPowerState(), which macOS calls once at a time

/* The board may lose power in its sleep, and with it all that the HVS, the MOP and the panel were told.
 * macOS calls this when it turns the display off before a sleep and on after it, and also at the start,
 * when compose_thread() is already at work. */
unsigned long panel_setPowerState(void *, unsigned long state, IOService *) noexcept {
    auto &d = g_primary;
    auto &c = g_composer;
    if (state ? !g_panel_off : g_panel_off || !power::sleeping()) return 0;   /* kIOPMAckImplied */
    power::Doing step(power::panel);
    if (c.active) {
        platform::ScopedIoLock held(d.fb_lock);
        if (!state) {
            c.asleep = true;
            kpi_thread_wakeup_prim(&c.requests, false, kThreadAwakened);
            kpi_thread_wakeup_prim(&c.resting, false, kThreadAwakened);
            while (!c.parked) (void)kpi_IOLockSleep(d.fb_lock, &c.parked, kThreadUnint);
        }
    }
    if (!state) {
        uconsole_display::sleep();
        g_panel_off = true;
        return 0;
    }
    uint32_t version = 0u;
    const bool composes = !c.active || g_writeback.start(version);
    const bool lit = uconsole_display::wake();
    if (!composes || !lit)
        klog("[pectin:uconsole] wake: composition %s, panel %s\n", composes ? "ready" : "FAILED", lit ? "on" : "FAILED");
    if (c.active && composes && lit) {
        platform::ScopedIoLock held(d.fb_lock);
        load_filter(d);
        c.requests.add(true);
        c.asleep = false;
        kpi_IOLockWakeup(d.fb_lock, &c.asleep, false);
    }
    g_panel_off = !(composes && lit);
    brightness::panel_woke();
    return 0;
}

/* Composes one frame before the panel starts and looks at the result. macOS has to learn the shape
 * of its display right after this, and only a landscape one needs the HVS and the MOP. False: show
 * the portrait desktop directly. */
[[gnu::cold, clang::minsize]] bool compositor_start(DisplayState &d) noexcept {
    auto &c = g_composer;
    auto *desktop = reinterpret_cast<uint32_t *>(d.fb_pixels);
    constexpr uint32_t bytes = kDesktopStride * kDesktopSize.height;
    scanout_image::Image image{};
    uint32_t version = 0u;
    unsigned corners = 0u;
    WritebackResult result{};

    const auto put_corners = [&](bool colored) noexcept {
        for (unsigned i = 0; i < 4u; ++i) {
            const auto p = writeback::corner(i, kDesktopSize);
            desktop[p.y * (kDesktopStride / 4u) + p.x] = colored ? writeback::corner_colors[i] : 0xff000000u;
        }
        cpu_cache_clean_inv(d.fb_pixels, bytes);
        platform::dsb_sy();
    };
    bool ok = g_writeback.start(version) && allocate_pointer(d);
    for (auto &buffer : c.buffers) ok = ok && buffer.alloc(kPanelStride * kPanelSize.height, 65536u);
    ok = ok && scanout_image::compose(g_hvs_d0, writeback::share, kDesktopSize.width, kDesktopSize.height,
                                      d.fb.phys_addr, kDesktopStride, hvs::context, false, image);
    if (ok) {
        for (unsigned i = 0; i < 8u; ++i) d.hvs_primary[i] = image.words[i];
        load_filter(d);
        put_corners(true);
        const auto &target = c.buffers[c.outputs.front()];
        const writeback::Target output{target.phys, kPanelStride};
        result = g_writeback.run(scene_locked(d), kDesktopSize, output);
        const auto *pixels = reinterpret_cast<const volatile uint32_t *>(target.pixels);
        if (result.ok)
            corners = writeback::right_corners(kDesktopSize, writeback::panel_turn, [=](writeback::Point p) noexcept {
                return pixels[p.y * (kPanelStride / 4u) + p.x];
            });
        put_corners(false);
        ok = corners == 15u && g_writeback.run(scene_locked(d), kDesktopSize, output).ok;
    }
    klog("[pectin:uconsole] composition %s: HVS 0x%02x, corners 0x%x, control 0x%08x, %u us, interrupt %u\n",
         ok ? "ready" : "unavailable, showing a portrait desktop", version & 0xffu, corners, result.control,
         result.us, result.interrupt ? 1u : 0u);
    if (ok) return c.active = true;

    // The MOP may have been given the address of a buffer. Keep that one if it cannot be stopped.
    const bool idle = !g_writeback.mop.valid() ||
                      !(g_writeback.mop.rd32(writeback::reg::control) & writeback::bit::busy);
    if (idle) for (auto &buffer : c.buffers) buffer.release();
    return false;
}
