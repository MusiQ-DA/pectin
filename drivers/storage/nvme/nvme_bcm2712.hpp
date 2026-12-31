#pragma once
/* BCM2712 PCIe1 x1 Root Complex & NVMe 1.4+ Native Block Storage Driver
 * for macOS 27.2.1 on Raspberry Pi 5.
 *
 * Uses BCM2712's hardware-verified 64 GiB inbound DMA setup (platform::configure_bcm2712_inbound_dma),
 * explicit ARM64 cache maintenance on host block buffers, uncached Admin/IO SQ/CQ rings,
 * SMART/Health telemetry, TRIM/DSM, HMB capability reporting, and CSTS.CFS reset recovery.
 */

#include "identify.hpp"

#include "raw_disk.hpp"
#include "vma2_kpi.hpp"

namespace pectin::nvme {

bool register_nvme() noexcept;
bool is_online() noexcept;
/* Whether the board may lose its power in the sleep that macOS is entering: there is no SSD, or it has saved
 * everything and is off. Ask once macOS has turned the devices off: before that it is false with an SSD. Takes no lock, so interrupts may be off. */
bool may_lose_power() noexcept;
void query_info(ControllerInfo &out) noexcept;
bool read_temperature_millic(uint32_t *out_millic) noexcept;
bool trim_range(uint64_t start_lba, uint32_t block_count) noexcept;

// Raw sector access for the startup keystore.
bool raw_disk_for_provider(const IORegistryEntry *provider, storage::RawDiskRef &ref) noexcept;
bool raw_read(const storage::RawDiskRef &ref, uint64_t lba, uint32_t nblks, void *buf) noexcept;
bool raw_write(const storage::RawDiskRef &ref, uint64_t lba, uint32_t nblks, const void *buf) noexcept;
bool raw_sync_cache(const storage::RawDiskRef &ref) noexcept;

} // namespace pectin::nvme
