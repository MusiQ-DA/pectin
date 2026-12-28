#include "hdmi_audio_bcm2712.hpp"
#include "hdmi_audio_format.hpp"
#include "hdmi_sink.hpp"
#include "uart_log.hpp"
#include "io_audio.hpp"

namespace pectin::hdmi_audio {
namespace {

using namespace io_audio;

constexpr uint32_t kHdmiTransport = 0x68646d69; // 'hdmi'
constexpr uint32_t kPcmBytes = kRingFrames * kMaxChannels * sizeof(int32_t);
constexpr uint32_t kPcmAllocation = (kPcmBytes + kHostPageSize - 1) & ~(kHostPageSize - 1);
constexpr uint32_t kWatchdogIntervalMs = 4;
constexpr uint64_t kStallIntervalNs = 64000000;

CustomMetaClass g_device_meta{}, g_engine_meta{};
AudioDevice *g_device;
AudioStream *g_stream;
IOBufferMemoryDescriptor *g_pcm_desc;
void *g_pcm;
uint64_t *g_device_vtable, *g_engine_vtable;
uint32_t g_running, g_frame;
LpcmRates g_rates;
StreamFormat g_format;
uint32_t g_last_polled_frame;
uint64_t g_last_progress, g_stall_interval;
IOTimerEventSource *g_watchdog, *g_refresh;
bool g_timer_armed, g_restart_after_fault;
// macOS remembers the volume of each output and sets it after startup.
uint32_t g_volume = volume::kUnity, g_muted, g_applied_gain = volume::kUnity;

const OSMetaClass *device_meta(AudioDevice *) noexcept { return g_device_meta.as_meta(); }
const OSMetaClass *engine_meta(AudioEngine *) noexcept { return g_engine_meta.as_meta(); }

void destroy_device(AudioDevice *device) noexcept {
    kpi_IOAudioDevice_dtor(device);
    kpi_IOFreeData(device, kDeviceSize);
}

void destroy_engine(AudioEngine *engine) noexcept {
    kpi_IOAudioEngine_dtor(engine);
    kpi_IOFreeData(engine, kEngineSize);
}

void release_timers(AudioEngine *engine) noexcept {
    set_sink_callback(nullptr, nullptr);
    remove_timer(engine, g_refresh);
    remove_timer(engine, g_watchdog);
    g_timer_armed = false;
}

void stop_service(AudioEngine *engine, IOService *provider) noexcept {
    release_timers(engine);
    kpi_IOAudioEngine_stop(engine, provider);
}

void free_engine(AudioEngine *engine) noexcept {
    release_timers(engine);
    // Let IOAudioFamily release the IOAudioStream before discarding its PCM buffer.
    kpi_IOAudioEngine_free(engine);
    g_stream = nullptr;
    g_pcm = nullptr;
    release(g_pcm_desc);
    g_pcm_desc = nullptr;
}

// Samples of 20 and 24 bits fill the high bits of a 32-bit word.
constexpr AudioFormat audio_format(const StreamFormat &format) noexcept {
    const uint8_t width = format.bits == 16 ? 16 : 32;
    return {format.channels, kLinearPcm, kSignedInt, format.bits, width, 1, 1, 1, 0};
}

bool matches(const AudioFormat &format, const StreamFormat &stream) noexcept {
    const AudioFormat expected = audio_format(stream);
    return format.channels == expected.channels && format.format == expected.format &&
           format.representation == expected.representation && format.depth == expected.depth &&
           format.width == expected.width && format.alignment == expected.alignment &&
           format.byte_order == expected.byte_order && format.mixable == expected.mixable;
}

IOReturn format_changed(AudioEngine *, AudioStream *, const AudioFormat *format,
                        const SampleRate *rate) noexcept {
    StreamFormat next = g_format;
    if (format) {
        next.channels = static_cast<uint8_t>(format->channels);
        next.bits = format->depth;
        if (!matches(*format, next)) return kIOReturnUnsupported;
    }
    if (rate) {
        if (rate->fraction != 0) return kIOReturnUnsupported;
        next.hz = rate->whole;
    }
    if (!supported_format(g_rates, next)) return kIOReturnUnsupported;
    if (next == g_format) return kIOReturnSuccess;
    // IOAudioFamily pauses the engine before changing its format.
    if (g_timer_armed) return kIOReturnBusy;
    g_format = next;
    return kIOReturnSuccess;
}

IOReturn format_changed_extended(AudioEngine *engine, AudioStream *stream, const AudioFormat *format,
                                 const FormatExtension *, const SampleRate *rate) noexcept {
    return format_changed(engine, stream, format, rate);
}

bool valid_buffer(void *pcm, uint32_t first, uint32_t count,
                  const AudioFormat *format, AudioStream *stream) noexcept {
    return pcm == g_pcm && stream == g_stream && format && matches(*format, g_format) &&
           first < kRingFrames && count <= kRingFrames - first;
}

IOReturn clip(AudioEngine *, const void *mix, void *pcm, uint32_t first, uint32_t count,
              const AudioFormat *format, AudioStream *stream) noexcept {
    if (!mix || !valid_buffer(pcm, first, count, format, stream)) return kIOReturnBadArgument;
    const auto *bits = static_cast<const uint8_t *>(mix);
    const uint32_t gain = __atomic_load_n(&g_muted, __ATOMIC_RELAXED) ? 0 : __atomic_load_n(&g_volume, __ATOMIC_RELAXED);
    for (uint32_t frame = first; frame < first + count; ++frame) {
        g_applied_gain = volume::approach(g_applied_gain, gain);
        int32_t samples[kMaxChannels]{};
        for (uint32_t channel = 0; channel < format->channels; ++channel) {
            const uint32_t index = frame * format->channels + channel;
            uint32_t word;
            mem_copy(&word, bits + index * sizeof(word), sizeof(word));
            const int32_t sample = volume::to_pcm(word, g_applied_gain, format->depth);
            samples[channel] = sample << (24 - format->depth);
            if (format->width == 16) static_cast<int16_t *>(pcm)[index] = static_cast<int16_t>(sample);
            else static_cast<int32_t *>(pcm)[index] = sample << (32 - format->depth);
        }
        write_frame(frame, samples);
    }
    write_barrier();
    return kIOReturnSuccess;
}

IOReturn erase(AudioEngine *engine, const void *mix, void *pcm, uint32_t first, uint32_t count,
               const AudioFormat *format, AudioStream *stream) noexcept {
    if (!valid_buffer(pcm, first, count, format, stream)) return kIOReturnBadArgument;
    const IOReturn ret = kpi_IOAudioEngine_eraseOutputSamples(engine, mix, pcm, first, count, format, stream);
    if (ret != kIOReturnSuccess) return ret;
    constexpr int32_t silence[kMaxChannels]{};
    for (uint32_t frame = first; frame < first + count; ++frame) write_frame(frame, silence);
    write_barrier();
    return kIOReturnSuccess;
}

void stop_failed_stream(AudioEngine *engine, const char *why, bool hdmi_active) noexcept {
    __atomic_store_n(&g_running, 0, __ATOMIC_RELEASE);
    g_restart_after_fault = true;
    log_transport_state(hdmi_active);
    vlog("[pectin:audio] watchdog: %s, last frame=%u\n", why, g_last_polled_frame);
    // On the engine's work loop, use IOAudioFamily's stop path. It cancels
    // this timer via performAudioEngineStop, then updates state and notifies HAL.
    const IOReturn ret = kpi_IOAudioEngine_stopAudioEngine(engine);
    vlog("[pectin:audio] watchdog stopAudioEngine rc=0x%08x engine=%u\n",
         ret, kpi_IOAudioEngine_getState(engine));
}

void on_dma_wrap(void *ctx, uint64_t ts) noexcept {
    if (__atomic_load_n(&g_running, __ATOMIC_ACQUIRE) == 0) return;
    auto *engine = static_cast<AudioEngine *>(ctx);
    __atomic_store_n(&g_last_progress, ts, __ATOMIC_RELAXED);
    kpi_IOAudioEngine_takeTimeStamp(engine, true, &ts);
}

void timer_tick(OSObject *target, IOTimerEventSource *timer) noexcept {
    if (__atomic_load_n(&g_running, __ATOMIC_ACQUIRE) == 0) return;
    auto *engine = reinterpret_cast<AudioEngine *>(target);
    const uint64_t now = kpi_mach_absolute_time();
    uint32_t frame = g_last_polled_frame;
    const bool present = link_ok() && link_clock_unchanged();
    const bool advanced = present && dma_frame(frame) && frame != g_last_polled_frame;
    if (advanced) {
        __atomic_store_n(&g_last_progress, now, __ATOMIC_RELAXED);
        if (!irq_active() && frame < g_last_polled_frame) {
            uint64_t elapsed = 0;
            kpi_nanoseconds_to_absolutetime(static_cast<uint64_t>(frame) * 1000000000ULL / g_format.hz, &elapsed);
            uint64_t timestamp = now >= elapsed ? now - elapsed : now;
            kpi_IOAudioEngine_takeTimeStamp(engine, true, &timestamp);
        }
        g_last_polled_frame = frame;
        __atomic_store_n(&g_frame, frame, __ATOMIC_RELAXED);
    }
    const uint64_t last_prog = __atomic_load_n(&g_last_progress, __ATOMIC_RELAXED);
    if (!present || (now > last_prog && now - last_prog >= g_stall_interval)) {
        stop_failed_stream(engine, present ? "DMA position stalled" : "HDMI link changed", present);
        return;
    }
    const uint32_t interval_ms = irq_active() ? 100u : kWatchdogIntervalMs;
    if (kpi_IOTimerEventSource_setTimeoutMS(timer, interval_ms) != kIOReturnSuccess) {
        stop_failed_stream(engine, "could not rearm watchdog", present);
    }
}

uint32_t current_frame(AudioEngine *) noexcept {
    uint32_t frame;
    if (__atomic_load_n(&g_running, __ATOMIC_ACQUIRE) != 0 && dma_frame(frame)) return frame;
    return __atomic_load_n(&g_frame, __ATOMIC_RELAXED);
}

bool high_res_intervals(AudioEngine *) noexcept { return false; }

IOReturn start_client(AudioEngine *engine, AudioEngineUserClient *client) noexcept {
    const uint32_t state = kpi_IOAudioEngine_getState(engine);
    const uint32_t power = kpi_IOAudioDevice_getPowerState(g_device);
    const uint32_t pending = kpi_IOAudioDevice_getPendingPowerState(g_device);
    vlog("[pectin:audio] startClient: engine=%u power=%u pending=%u\n", state, power, pending);
    const IOReturn rc = kpi_IOAudioEngine_startClient(engine, client);
    vlog("[pectin:audio] startClient rc=0x%08x\n", rc);
    return rc;
}

IOReturn increment_active_clients(AudioEngine *engine) noexcept {
    if (g_restart_after_fault && kpi_IOAudioEngine_getState(engine) != kEngineStopped) return kPlaybackOffline;
    IOReturn ret = kpi_IOAudioEngine_incrementActiveUserClients(engine);
    if (ret != kIOReturnSuccess || !g_restart_after_fault) return ret;
    // If any earlier clients are still online, the native increment does
    // not start a stopped engine. Restart here and roll back this client on failure.
    ret = kpi_IOAudioEngine_startAudioEngine(engine);
    if (ret != kIOReturnSuccess) (void)kpi_IOAudioEngine_decrementActiveUserClients(engine);
    return ret;
}

IOReturn start_engine(AudioEngine *engine) noexcept {
    vlog("[pectin:audio] performAudioEngineStart: PCM=%u Hz %u ch %u bit timer=%u\n",
         g_format.hz, g_format.channels, g_format.bits, g_timer_armed ? 1u : 0u);
    if (g_timer_armed) return kIOReturnBusy;
    if (const IOReturn ret = add_timer(engine, timer_tick, g_watchdog); ret != kIOReturnSuccess) return ret;
    g_last_polled_frame = 0;
    __atomic_store_n(&g_frame, 0, __ATOMIC_RELAXED);
    mem_zero(g_pcm, kPcmBytes);
    set_wrap_callback(on_dma_wrap, engine);
    if (!start(g_format)) return kPlaybackOffline;
    kpi_IOAudioEngine_takeTimeStamp(engine, false, nullptr);
    g_last_progress = kpi_mach_absolute_time();
    kpi_nanoseconds_to_absolutetime(kStallIntervalNs, &g_stall_interval);
    const uint32_t interval_ms = irq_active() ? 100u : kWatchdogIntervalMs;
    const IOReturn ret = kpi_IOTimerEventSource_setTimeoutMS(g_watchdog, interval_ms);
    if (ret != kIOReturnSuccess) {
        vlog("[pectin:audio] start rejected: could not arm DMA watchdog rc=0x%08x\n", ret);
        (void)stop();
        return ret;
    }
    g_timer_armed = true;
    g_restart_after_fault = false;
    __atomic_store_n(&g_running, 1, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}

IOReturn stop_engine(AudioEngine *) noexcept {
    __atomic_store_n(&g_running, 0, __ATOMIC_RELEASE);
    if (g_timer_armed) {
        kpi_IOTimerEventSource_cancelTimeout(g_watchdog);
        g_timer_armed = false;
    }
    return stop_transport() ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn volume_changed(OSObject *, AudioControl *, int32_t, int32_t level) noexcept {
    if (level < 0 || level > volume::kMaxLevel) return kIOReturnBadArgument;
    __atomic_store_n(&g_volume, volume::gain(level), __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

IOReturn mute_changed(OSObject *, AudioControl *, int32_t, int32_t muted) noexcept {
    __atomic_store_n(&g_muted, muted != 0 ? 1u : 0u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

void add_formats() noexcept {
    for (auto channels : hdmi_packets::kLpcmChannels)
        for (auto bits : hdmi_packets::kLpcmBits)
            for (const auto &rate : kPcmRates) {
                const StreamFormat format{rate.hz, channels, bits};
                if (!supported_format(g_rates, format)) continue;
                const AudioFormat available = audio_format(format);
                const SampleRate hz{rate.hz, 0};
                kpi_IOAudioStream_addAvailableFormat(g_stream, &available, &hz, &hz, nullptr, 0);
            }
}

void publish_speakers(AudioEngine *engine) noexcept {
    uint32_t channels = 2;
    for (size_t c = 0; c < sizeof(hdmi_packets::kLpcmChannels); ++c)
        for (auto rates : g_rates.rates[c])
            if (rates) channels = hdmi_packets::kLpcmChannels[c];
    set_speakers(engine, channels);
}

bool select_format(AudioEngine *engine, const StreamFormat &format) noexcept {
    g_format = format;
    const SampleRate rate{format.hz, 0};
    const AudioFormat stream = audio_format(format);
    kpi_IOAudioEngine_setSampleRate(engine, &rate);
    return kpi_IOAudioStream_setFormat(g_stream, &stream, false) == kIOReturnSuccess;
}

// Another monitor or video mode can change what fits. Runs on the engine's work loop.
void refresh_formats(OSObject *target, IOTimerEventSource *) noexcept {
    LpcmRates rates;
    if (!g_stream || !offered_rates(rates) || rates == g_rates) return;
    auto *engine = reinterpret_cast<AudioEngine *>(target);
    kpi_IOAudioEngine_beginConfigurationChange(engine);
    g_rates = rates;
    kpi_IOAudioStream_clearAvailableFormats(g_stream);
    add_formats();
    publish_speakers(engine);
    if (!supported_format(rates, g_format)) {
        (void)kpi_IOAudioEngine_pauseAudioEngine(engine);
        if (!select_format(engine, default_format(rates)))
            klog("[pectin:audio] no format for the new video mode\n");
        (void)kpi_IOAudioEngine_resumeAudioEngine(engine);
    }
    kpi_IOAudioEngine_completeConfigurationChange(engine);
}

void on_sink_change(void *) noexcept {
    if (g_refresh) (void)kpi_IOTimerEventSource_setTimeoutMS(g_refresh, 1);
}

bool engine_init_hardware(AudioEngine *engine, IOService *provider) noexcept {
    if (!kpi_IOAudioEngine_initHardware(engine, provider)) return false;
    if (!offered_rates(g_rates)) return false;
    kpi_IOAudioEngine_setDescription(engine, sink_name());
    kpi_IOAudioEngine_setNumSampleFramesPerBuffer(engine, kRingFrames);
    // Give CoreAudio enough lead to stay ahead of the DMA read pointer and FIFO.
    kpi_IOAudioEngine_setSampleOffset(engine, kBlockFrames);
    g_pcm_desc = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, kPcmAllocation, kHostPageSize);
    if (!g_pcm_desc) return false;
    g_pcm = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(g_pcm_desc);
    if (!g_pcm) return false;
    mem_zero(g_pcm, kPcmAllocation);
    auto *stream = kpi_IOAudioStream_alloc(&kpi_gMetaClass_IOAudioStream);
    if (!stream) return false;
    bool ok = kpi_IOAudioStream_initWithAudioEngine(stream, engine, kDirectionOutput, 1, sink_name(), nullptr);
    if (ok) {
        g_stream = stream;
        kpi_IOAudioStream_setSampleBuffer(stream, g_pcm, kPcmBytes);
        add_formats();
        publish_speakers(engine);
        ok = select_format(engine, default_format(g_rates)) &&
             kpi_IOAudioEngine_addAudioStream(engine, stream) == kIOReturnSuccess &&
             add_volume_controls(engine, volume_changed, mute_changed) &&
             add_timer(engine, refresh_formats, g_refresh) == kIOReturnSuccess;
    }
    if (ok) set_sink_callback(on_sink_change, nullptr);
    else g_stream = nullptr;
    release(stream);
    return ok;
}

bool device_init_hardware(AudioDevice *device, IOService *provider) noexcept {
    if (!kpi_IOAudioDevice_initHardware(device, provider)) return false;
    kpi_IOAudioDevice_setDeviceName(device, sink_name());
    kpi_IOAudioDevice_setManufacturerName(device, "Broadcom");
    kpi_IOAudioDevice_setDeviceModelName(device, controller_compatible());
    kpi_IOAudioDevice_setDeviceTransportType(device, kHdmiTransport);
    auto *engine = static_cast<AudioEngine *>(kpi_IOMallocData(kEngineSize));
    if (!engine) return false;
    mem_zero(engine, kEngineSize);
    kpi_IOAudioEngine_ctor(engine, g_engine_meta.as_meta());
    install_vptr(engine, g_engine_vtable);
    kpi_OSMetaClass_instanceConstructed(g_engine_meta.as_meta());
    const bool ok = kpi_IOAudioEngine_init(engine, nullptr) &&
                    kpi_IOAudioDevice_activateAudioEngine(device, engine) == kIOReturnSuccess;
    release(engine);
    return ok;
}

bool make_classes() noexcept {
    if (!register_classes(g_device_meta, "PectinBCM2712HDMIAudio", g_device_vtable,
                          g_engine_meta, "PectinBCM2712HDMIAudioEngine", g_engine_vtable)) return false;
    set_vslot(g_device_vtable, kpi::kSlotDtorD0, destroy_device);
    set_vslot(g_device_vtable, kpi::kSlotGetMetaClass, device_meta);
    set_vslot(g_device_vtable, kpi::kSlotAudioDeviceInitHardware, device_init_hardware);
    set_vslot(g_engine_vtable, kpi::kSlotDtorD0, destroy_engine);
    set_vslot(g_engine_vtable, kpi::kSlotFree, free_engine);
    set_vslot(g_engine_vtable, kpi::kSlotStop, stop_service);
    set_vslot(g_engine_vtable, kpi::kSlotGetMetaClass, engine_meta);
    set_vslot(g_engine_vtable, kpi::kSlotAudioEngineInitHardware, engine_init_hardware);
    set_vslot(g_engine_vtable, kpi::kSlotAudioCurrentFrame, current_frame);
    set_vslot(g_engine_vtable, kpi::kSlotAudioHiRes, high_res_intervals);
    set_vslot(g_engine_vtable, kpi::kSlotAudioStartEngine, start_engine);
    set_vslot(g_engine_vtable, kpi::kSlotAudioStartClient, start_client);
    set_vslot(g_engine_vtable, kpi::kSlotAudioIncrementClients, increment_active_clients);
    set_vslot(g_engine_vtable, kpi::kSlotAudioStopEngine, stop_engine);
    set_vslot(g_engine_vtable, kpi::kSlotAudioFormat, format_changed);
    set_vslot(g_engine_vtable, kpi::kSlotAudioFormatExtended, format_changed_extended);
    set_vslot(g_engine_vtable, kpi::kSlotAudioClip, clip);
    set_vslot(g_engine_vtable, kpi::kSlotAudioErase, erase);
    return true;
}

} // namespace

void register_device() noexcept {
    static bool attempted = false;
    if (!enabled() || __atomic_exchange_n(&attempted, true, __ATOMIC_ACQ_REL)) return;
    if (!prepare()) {
        klog("[pectin:audio] HDMI probe unavailable (boot sink, packet RAM or DMA channel)\n");
        return;
    }
    const char *hardware = controller_compatible();
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources) {
        klog("[pectin:audio] IOResources unavailable\n");
        return;
    }
    if (!make_classes()) {
        klog("[pectin:audio] IOAudioFamily metaclasses unavailable\n");
        return;
    }
    auto *device = static_cast<AudioDevice *>(kpi_IOMallocData(kDeviceSize));
    if (!device) return;
    mem_zero(device, kDeviceSize);
    kpi_IOAudioDevice_ctor(device, g_device_meta.as_meta());
    install_vptr(device, g_device_vtable);
    kpi_OSMetaClass_instanceConstructed(g_device_meta.as_meta());
    auto *service = reinterpret_cast<IOService *>(device);
    if (!kpi_IOAudioDevice_init(device, nullptr) || !kpi_IOService_attach(service, resources)) {
        klog("[pectin:audio] IOAudioDevice init or attach failed\n");
        release(device);
        return;
    }
    kpi_IORegistryEntry_setName(service, "PectinBCM2712HDMIAudio", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "compatible", hardware);
    kpi_IORegistryEntry_setPropStr(service, "PectinHDMIAudioPlaybackTrace", "direct-uart");
    const bool uart_ready = uartlog::ready();
    vlog("[pectin:audio] playback tracing: direct UART=%u\n", uart_ready ? 1u : 0u);
    g_device = device;
    if (!kpi_IOAudioDevice_start(device, resources)) {
        kpi_IOService_detach(service, resources);
        g_device = nullptr;
        release(device);
        klog("[pectin:audio] IOAudioFamily engine start failed\n");
        return;
    }
    kpi_IOService_registerService(service, 0);
    klog("[pectin:audio] %s: IOAudioFamily output for '%s' registered\n", hardware, sink_name());
}

} // namespace pectin::hdmi_audio
