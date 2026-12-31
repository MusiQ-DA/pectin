#pragma once
/* Bank 0 of the GPIO controller at 0x107d508500 and the pin functions at 0x107d504100 hold the settings of
 * several drivers' pins in the same registers: the power button, WL_ON and BT_ON. Whoever changes some bits
 * of one holds this lock from the read to the write, and never sleeps or waits with it. The controller at
 * 0x107d517c00, with the SD slot's pins, has its own in aon_gpio.hpp.
 *
 *     { GioPins held; gio.wr32(data, gio.rd32(data) | bit); }
 */

#include <stdint.h>

extern "C" bool kpi_ml_set_interrupts_enabled(bool enable);

namespace pectin {

class [[nodiscard]] GioPins final {
    static inline volatile uint32_t taken = 0u;
    bool interrupts_;
public:
    /* With interrupts off this thread keeps its core, so the wait of another core is short. */
    GioPins() noexcept : interrupts_(kpi_ml_set_interrupts_enabled(false)) {
        while (__atomic_exchange_n(&taken, 1u, __ATOMIC_ACQUIRE))
            while (__atomic_load_n(&taken, __ATOMIC_RELAXED)) {}
    }
    ~GioPins() {
        __atomic_store_n(&taken, 0u, __ATOMIC_RELEASE);
        (void)kpi_ml_set_interrupts_enabled(interrupts_);
    }
    GioPins(const GioPins &) = delete;
    GioPins &operator=(const GioPins &) = delete;
};

}  // namespace pectin
