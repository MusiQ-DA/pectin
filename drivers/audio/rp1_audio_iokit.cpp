#include "power_plane.hpp"
#include "suspend_bcm2712.hpp"
#include "rp1_audio_output.hpp"
#include "rp1_audio.hpp"
#include "ioaudio.hpp"
#include "volume.hpp"
#include "dma.hpp"
#include "edges.hpp"
#include "pcie.hpp"
#include "platform.hpp"
#include "rp1.hpp"
#include "rp1_msi.hpp"
#include "uart_log.hpp"
#include "uconsole.hpp"

/* The uConsole's speakers and headphone jack as the built-in output of macOS.
 *
 * RP1's DMA controller reads the sample buffer that IOAudioFamily writes, as a ring.
 * Its interrupt, once per block, renews the ring and takes the time at each wrap.
 * The monitor thread follows the headphone jack and writes the bring-up trace, since
 * neither may hold up the interrupt handler or the audio work loop. */
namespace pectin::rp1_audio {
namespace {

using namespace ioaudio;

constexpr uint32_t kBuiltInTransport = 0x626c746e; // 'bltn', IOAudioDefines.h
// IOKit/IOReturn.h defines Offline as 0x2d7. The shared alias means NotAttached.
constexpr IOReturn kPlaybackOffline = static_cast<IOReturn>(0xe00002d7u);
constexpr char kOutputName[] = "Built-in Output";
constexpr uint32_t kPwmFunction = 4u; // AUDIO_OUT on GPIO12 and GPIO13
constexpr AudioFormat kFormat{2u, kLinearPcm, kSignedInt, 16u, 16u, 1u, 1u, 1u, 0u};
// CoreAudio stays this far ahead of the DMA, which itself is up to 48 frames ahead of the output.
constexpr uint32_t kSafetyFrames = 192u;
constexpr uint32_t kWatchdogMs = 100u;
constexpr uint32_t kJackSettleMs = 50u;

enum Report : uint32_t { kStarted = 1u, kFirstBlock = 2u, kFault = 4u };

struct State {
    MmioRegion clocks, block, dmac;
    header::Bank<MmioRegion> pins;
    platform::UncachedDmaRegion memory; // the ring, then the list
    uint64_t ring_bus;
    IOLock *lock;       // amplifier and jack
    IOSimpleLock *spin; // reports
    bool playing, headphones;

    AudioEngine *engine;
    AudioStream *stream;
    IOTimerEventSource *watchdog;
    uint32_t running, frame, last_frame, watched_frame;
    uint32_t fault;     // status bits of the DMA controller, or 1 for a stall
    bool restart;
    uint32_t volume, muted, applied;

    void *event;        // what the monitor thread sleeps on
    uint32_t reports, blocks, finished;
};
State *g;

struct Engine { uint64_t unused; }; // There is one output, so its state is above.
constinit Classes g_classes{};

dma::Controller<MmioRegion> controller() noexcept { return {g->dmac}; }
volatile dma::Item (&list())[kBlocks] {
    return *reinterpret_cast<volatile dma::Item (*)[kBlocks]>(g->memory.uncached_va + kRingBytes);
}
void sleep_us(uint32_t us) noexcept {
    if (us < 1000u) kpi_IODelay(us);
    else kpi_IOSleep(us / 1000u);
}

void trace(const char *label, uint32_t a, uint32_t b) noexcept {
    klog("[pectin:audio] %s %x %x\n", label, a, b);
}

/* The caller has interrupts disabled. */
void report(uint32_t what) noexcept {
    kpi_IOSimpleLockLock(g->spin);
    g->reports |= what;
    (void)kpi_thread_wakeup_prim(g->event, false, kThreadAwakened);
    kpi_IOSimpleLockUnlock(g->spin);
}
void report_from_thread(uint32_t what) noexcept {
    const bool enabled = kpi_ml_set_interrupts_enabled(false);
    report(what);
    kpi_ml_set_interrupts_enabled(enabled);
}

/* ---- Amplifier and headphone jack ---- */

/* The speakers are on only while something plays and no plug is in the jack. The
 * caller holds lock. */
void switch_amplifier() noexcept {
    g->pins.set(uconsole::kPaEnablePin, g->playing && !g->headphones);
    platform::dsb_sy();
}
void set_playing(bool playing) noexcept {
    platform::ScopedIoLock held(g->lock);
    g->playing = playing;
    switch_amplifier();
}
bool jack_high() noexcept { return g->pins.read(uconsole::kHpDetPin) != 0u; }
bool read_jack() noexcept {
    const bool headphones = plugged(jack_high, sleep_us);
    platform::ScopedIoLock held(g->lock);
    const bool changed = headphones != g->headphones;
    g->headphones = headphones;
    switch_amplifier();
    return changed;
}

/* The contact bounces, and with loud sound it can move at audio rate. Keep the
 * interrupt off meanwhile, and look once more after turning it on again. */
bool settle_jack() noexcept {
    header::watch(uconsole::kHpDetPin, false);
    kpi_IOSleep(kJackSettleMs);
    const bool changed = read_jack();
    header::watch(uconsole::kHpDetPin, true);
    return jack_high() != g->headphones ? read_jack() != changed : changed;
}

bool jack_interrupts() noexcept {
    const auto *board = header::board;
    return board && board->edgeLock && (board->irq.enabled & 1u);
}

/* Sleeps until there is a report or the jack's pin has changed. */
uint32_t wait(bool jack, bool &moved) noexcept {
    uint64_t deadline, hour;
    kpi_clock_get_uptime(&deadline);
    kpi_nanoseconds_to_absolutetime(3600ull * 1000000000ull, &hour);
    const bool enabled = kpi_ml_set_interrupts_enabled(false);
    kpi_IOSimpleLockLock(g->spin);
    if (jack) kpi_IOSimpleLockLock(header::board->edgeLock);
    const uint32_t reports = g->reports;
    g->reports = 0u;
    moved = false;
    if (jack) {
        auto &edges = header::board->events[uconsole::kHpDetPin];
        moved = edges.rising || edges.falling;
        edges = {};
    }
    const bool block = !reports && !moved &&
                       kpi_assert_wait_deadline(g->event, kThreadUnint, deadline + hour) == kThreadWaiting;
    if (jack) kpi_IOSimpleLockUnlock(header::board->edgeLock);
    kpi_IOSimpleLockUnlock(g->spin);
    kpi_ml_set_interrupts_enabled(enabled);
    if (block) (void)kpi_thread_block(nullptr);
    return reports;
}

void monitor(void *) noexcept {
    const bool jack = jack_interrupts();
    if (jack) (void)settle_jack();
    trace("audio: jack", g->headphones, jack);
    uint32_t seen = 0u, moves = 0u;
    for (;;) {
        bool moved;
        const uint32_t reports = wait(jack, moved), news = reports & ~seen;
        seen |= reports;
        /* Without the pin's interrupt, a plug counts from the next playback on. */
        if (!jack && (reports & kStarted)) (void)read_jack();
        if (news & kStarted) trace("audio: playing", g->headphones, g->pins.rio.rd32(0u));
        if (news & kFirstBlock) trace("audio: first block", g->last_frame, g->finished);
        if (news & kFault) trace("audio: fault", g->fault, g->blocks);
        if (moved && settle_jack() && moves++ < 2u) trace("audio: jack", g->headphones, 1u);
    }
}

/* ---- DMA ---- */

bool current(uint32_t &frame) noexcept {
    return dma::position(g->dmac.rd32(dma::channel(dma::kChannel) + dma::kSource), g->ring_bus, frame);
}

void interrupt(OSObject *, void *, IOService *, int) noexcept {
    const uint32_t status = controller().acknowledge();
    rp1::msi::acknowledge(rp1::msi::dma);
    if (!__atomic_load_n(&g->running, __ATOMIC_ACQUIRE)) return;
    const uint64_t now = kpi_mach_absolute_time();
    if (status & dma::kErrors) {
        g->fault = status; // the watchdog stops the engine
        report(kFault);
        return;
    }
    g->finished += dma::rearm(list());
    platform::dsb_sy();
    uint32_t frame;
    if (!current(frame)) return;
    if (frame < g->last_frame) {
        uint64_t age = 0u;
        kpi_nanoseconds_to_absolutetime(wrap_age_ns(frame), &age);
        uint64_t wrapped = now - age;
        kpi_IOAudioEngine_takeTimeStamp(g->engine, true, &wrapped);
    }
    g->last_frame = frame;
    if (!g->blocks++) report(kFirstBlock);
}

bool connect_interrupt() noexcept {
    if (!rp1::msi::prepare(rp1::base())) return false;
    auto *entry = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/rp1-msi");
    if (!entry) return false;
    auto *nub = static_cast<IOService *>(kpi_OSMetaClassBase_metaCast(entry, "IOService"));
    constexpr int vector = rp1::msi::dmaVector;
    if (nub && kpi_IOService_registerInterrupt(nub, vector, reinterpret_cast<OSObject *>(nub), interrupt,
                                               nullptr) == kIOReturnSuccess) {
        if (kpi_IOService_enableInterrupt(nub, vector) == kIOReturnSuccess &&
            rp1::msi::route(rp1::msi::dma, vector, rp1::msi::Trigger::level))
            return true; // the interrupt keeps its reference to the nub
        kpi_IOService_disableInterrupt(nub, vector);
        kpi_IOService_unregisterInterrupt(nub, vector);
    }
    release(entry);
    return false;
}

/* ---- IOAudioFamily ---- */

void stop_service(AudioEngine *engine, IOService *provider) noexcept {
    remove_timer(engine, g->watchdog);
    kpi_IOAudioEngine_stop(engine, provider);
}
void free_engine(AudioEngine *engine) noexcept {
    remove_timer(engine, g->watchdog);
    kpi_IOAudioEngine_free(engine);
}

uint32_t current_frame(AudioEngine *) noexcept {
    uint32_t frame;
    if (__atomic_load_n(&g->running, __ATOMIC_ACQUIRE) && current(frame)) g->frame = frame;
    return g->frame;
}

IOReturn stop_engine(AudioEngine *) noexcept {
    __atomic_store_n(&g->running, 0u, __ATOMIC_RELEASE);
    if (g->watchdog) kpi_IOTimerEventSource_cancelTimeout(g->watchdog);
    set_playing(false); // before the samples end, so that the speakers do not click
    const bool stopped = controller().stop(sleep_us);
    out::silence(g->block);
    if (!stopped) g->fault = 1u;
    return stopped ? kIOReturnSuccess : kIOReturnIOError;
}

/* The position moves unless the DMA has stopped. This checks only that. */
void watch_progress(OSObject *target, IOTimerEventSource *timer) noexcept {
    if (!__atomic_load_n(&g->running, __ATOMIC_ACQUIRE)) return;
    uint32_t frame;
    const bool moves = current(frame) && frame != g->watched_frame;
    if (moves && !g->fault) {
        g->watched_frame = frame;
        if (kpi_IOTimerEventSource_setTimeoutMS(timer, kWatchdogMs) == kIOReturnSuccess) return;
    }
    if (!g->fault) g->fault = 1u;
    report_from_thread(kFault);
    g->restart = true;
    /* IOAudioFamily's own path tells CoreAudio, and calls stop_engine(). */
    (void)kpi_IOAudioEngine_stopAudioEngine(reinterpret_cast<AudioEngine *>(target));
}

IOReturn start_engine(AudioEngine *engine) noexcept {
    if (const IOReturn ret = add_timer(engine, watch_progress, g->watchdog); ret != kIOReturnSuccess) return ret;
    if (g->fault && !controller().reset(sleep_us)) return kPlaybackOffline;
    g->fault = 0u;
    mem_zero(reinterpret_cast<void *>(g->memory.uncached_va), kRingBytes);
    dma::build(const_cast<dma::Item (&)[kBlocks]>(list()), g->ring_bus + kRingBytes, g->ring_bus);
    platform::dsb_sy();
    g->frame = g->last_frame = 0u;
    g->watched_frame = kRingFrames;
    if (!controller().start(g->ring_bus + kRingBytes)) return kPlaybackOffline;
    kpi_IOAudioEngine_takeTimeStamp(engine, false, nullptr);
    __atomic_store_n(&g->running, 1u, __ATOMIC_RELEASE);
    if (const IOReturn ret = kpi_IOTimerEventSource_setTimeoutMS(g->watchdog, kWatchdogMs); ret != kIOReturnSuccess) {
        (void)stop_engine(engine);
        return ret;
    }
    g->restart = false;
    set_playing(true); // the output is at its centre level, and the ring is still silent
    report_from_thread(kStarted);
    return kIOReturnSuccess;
}

/* After a fault, clients that stayed online keep IOAudioFamily from starting a
 * stopped engine for the next one. Start it here. */
IOReturn increment_active_clients(AudioEngine *engine) noexcept {
    if (g->restart && kpi_IOAudioEngine_getState(engine) != kEngineStopped) return kPlaybackOffline;
    IOReturn ret = kpi_IOAudioEngine_incrementActiveUserClients(engine);
    if (ret != kIOReturnSuccess || !g->restart) return ret;
    ret = kpi_IOAudioEngine_startAudioEngine(engine);
    if (ret != kIOReturnSuccess) (void)kpi_IOAudioEngine_decrementActiveUserClients(engine);
    return ret;
}

IOReturn format_changed(AudioEngine *, AudioStream *, const AudioFormat *format, const SampleRate *rate) noexcept {
    if (format && (format->channels != kFormat.channels || format->format != kFormat.format ||
                   format->representation != kFormat.representation || format->depth != kFormat.depth ||
                   format->width != kFormat.width)) return kIOReturnUnsupported;
    return rate && (rate->whole != kRate || rate->fraction) ? kIOReturnUnsupported : kIOReturnSuccess;
}
IOReturn format_changed_extended(AudioEngine *engine, AudioStream *stream, const AudioFormat *format,
                                 const FormatExtension *, const SampleRate *rate) noexcept {
    return format_changed(engine, stream, format, rate);
}

IOReturn clip(AudioEngine *, const void *mix, void *pcm, uint32_t first, uint32_t count, const AudioFormat *,
              AudioStream *) noexcept {
    if (!mix || !pcm || first >= kRingFrames || count > kRingFrames - first) return kIOReturnBadArgument;
    const uint32_t gain = __atomic_load_n(&g->muted, __ATOMIC_RELAXED) ? 0u
                                                                       : __atomic_load_n(&g->volume, __ATOMIC_RELAXED);
    g->applied = convert(static_cast<const uint8_t *>(mix) + size_t{first} * 8u,
                         static_cast<uint32_t *>(pcm) + first, count, g->applied, gain);
    platform::dsb_sy();
    return kIOReturnSuccess;
}

IOReturn volume_changed(OSObject *, AudioControl *, int32_t, int32_t level) noexcept {
    if (level < 0 || level > volume::kMaxLevel) return kIOReturnBadArgument;
    __atomic_store_n(&g->volume, volume::gain(level), __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}
IOReturn mute_changed(OSObject *, AudioControl *, int32_t, int32_t muted) noexcept {
    __atomic_store_n(&g->muted, muted != 0 ? 1u : 0u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

// Left and right, as numbered in IOAudioTypes.h.
void set_speakers(AudioEngine *engine) noexcept {
    auto *list = kpi_OSArray_withCapacity(2u);
    if (!list) return;
    for (uint32_t speaker = 1u; speaker <= 2u; ++speaker) {
        auto *label = kpi_OSNumber_withNumber(speaker, 32u);
        if (label) (void)kpi_OSArray_setObject(list, label);
        release(label);
    }
    (void)kpi_IORegistryEntry_setPropObj(engine, "IOAudioEngineOutputChannelLayout", reinterpret_cast<OSObject *>(list));
    release(list);
}

bool engine_init_hardware(AudioEngine *engine, IOService *provider) noexcept {
    if (!kpi_IOAudioEngine_initHardware(engine, provider)) return false;
    constexpr SampleRate rate{kRate, 0u};
    kpi_IOAudioEngine_setDescription(engine, kOutputName);
    kpi_IOAudioEngine_setNumSampleFramesPerBuffer(engine, kRingFrames);
    kpi_IOAudioEngine_setSampleOffset(engine, kSafetyFrames);
    kpi_IOAudioEngine_setSampleRate(engine, &rate);
    auto *stream = kpi_IOAudioStream_alloc(&kpi_gMetaClass_IOAudioStream);
    if (!stream) return false;
    bool ok = kpi_IOAudioStream_initWithAudioEngine(stream, engine, kDirectionOutput, 1u, kOutputName, nullptr);
    if (ok) {
        kpi_IOAudioStream_setSampleBuffer(stream, reinterpret_cast<void *>(g->memory.uncached_va), kRingBytes);
        kpi_IOAudioStream_addAvailableFormat(stream, &kFormat, &rate, &rate, nullptr, 0u);
        set_speakers(engine);
        ok = kpi_IOAudioStream_setFormat(stream, &kFormat, false) == kIOReturnSuccess &&
             kpi_IOAudioEngine_addAudioStream(engine, stream) == kIOReturnSuccess &&
             add_controls(engine, volume_changed, mute_changed);
    }
    release(stream);
    return ok;
}

bool device_init_hardware(AudioDevice *device, IOService *provider) noexcept {
    if (!kpi_IOAudioDevice_initHardware(device, provider)) return false;
    kpi_IOAudioDevice_setDeviceName(device, kOutputName);
    kpi_IOAudioDevice_setManufacturerName(device, "Raspberry Pi");
    kpi_IOAudioDevice_setDeviceModelName(device, "raspberrypi,rp1-audio-out");
    kpi_IOAudioDevice_setDeviceTransportType(device, kBuiltInTransport);
    g->engine = add_engine(g_classes, device);
    return g->engine != nullptr;
}

bool make() noexcept {
    if (!make_classes<g_classes, Engine>("PectinRP1Audio", "PectinRP1AudioEngine")) return false;
    set_vslot(g_classes.device_vtable, kpi::kSlotAudioDeviceInitHardware, device_init_hardware);
    auto *e = g_classes.engine_vtable;
    set_vslot(e, kpi::kSlotFree, free_engine);
    set_vslot(e, kpi::kSlotStop, stop_service);
    set_vslot(e, kpi::kSlotAudioEngineInitHardware, engine_init_hardware);
    set_vslot(e, kpi::kSlotAudioCurrentFrame, current_frame);
    set_vslot(e, kpi::kSlotAudioStartEngine, start_engine);
    set_vslot(e, kpi::kSlotAudioIncrementClients, increment_active_clients);
    set_vslot(e, kpi::kSlotAudioStopEngine, stop_engine);
    set_vslot(e, kpi::kSlotAudioFormat, format_changed);
    set_vslot(e, kpi::kSlotAudioFormatExtended, format_changed_extended);
    set_vslot(e, kpi::kSlotAudioClip, clip);
    return true;
}

bool start_clock_and_dma() noexcept {
    /* The amplifiers stay off until something plays. */
    g->pins.mux(uconsole::kPaEnablePin, uconsole::kCtrlFuncselGpio, RP1NoPull, true, false);
    g->pins.mux(uconsole::kHpDetPin, uconsole::kCtrlFuncselGpio, RP1NoPull);
    return clock::start(g->clocks, sleep_us) && controller().reset(sleep_us);
}

void start_output() noexcept {
    /* Both outputs are low when the pins change over, and then rise slowly. */
    out::configure(g->block);
    g->pins.mux(uconsole::kPwm0Pin, kPwmFunction, RP1NoPull);
    g->pins.mux(uconsole::kPwm1Pin, kPwmFunction, RP1NoPull);
    out::unmute(g->block);
}

/* The sleep may have taken the power. Sound that played on into it has lost its DMA, which the engine's
 * watchdog sees: it stops the engine, and the next client starts it again. */
IOReturn system_power(void *, void *, uint32_t type, IOService *, void *argument, unsigned long) noexcept {
    if (power::event(type, argument) != power::Event::wakes) return kIOReturnSuccess;
    power::Doing step(power::audio);
    if (__atomic_load_n(&g->running, __ATOMIC_ACQUIRE)) g->fault = 1u;
    const bool ready = start_clock_and_dma();
    if (ready) start_output();
    else g->fault = 1u;
    if (jack_interrupts()) {
        /* The pin's setup is gone, and the plug may have moved meanwhile. The monitor looks at it again. */
        header::watch(uconsole::kHpDetPin, true);
        header::EdgeGuard guard;
        ++header::board->events[uconsole::kHpDetPin].rising;
        (void)kpi_thread_wakeup_prim(g->event, false, kThreadAwakened);
    }
    klog("[pectin:audio] wake: %s\n", ready ? "ready" : "NOT ready");
    return kIOReturnSuccess;
}

/* Returns the step that failed, or 0. */
uint32_t bring_up() noexcept {
    const uint64_t base = rp1::base();
    if (!base || !g->clocks.map(base + clock::kOffset, 0xd000u) || !g->block.map(base + out::kOffset, 0x1000u) ||
        !g->dmac.map(base + dma::kOffset, 0x1000u) ||
        !g->pins.control.map(base + uconsole::kGpioBank0Offset, 0x4000u) ||
        !g->pins.rio.map(base + uconsole::kRioBank0Offset, 0x4000u) ||
        !g->pins.pads.map(base + uconsole::kPadsBank0Offset, 0x80u)) return 1u;
    if (!g->memory.alloc(kRingBytes + 4096u)) return 2u;
    g->ring_bus = platform::phys_to_rp1_dma(g->memory.phys);
    if (!start_clock_and_dma()) return 3u;
    if (!connect_interrupt()) return 5u;
    start_output();
    (void)read_jack();
    if (!make()) return 6u;
    return publish(g_classes, "PectinRP1Audio", "raspberrypi,rp1-audio-out") &&
           kpi_registerPrioritySleepWakeInterest(system_power, nullptr, nullptr) ? 0u : 7u;
}

void start(void *) noexcept {
    const uint32_t failed = bring_up();
    trace("audio: ready", failed, g->clocks.rd32(clock::kPllInt));
    /* Output that never started has nothing to bring back. */
    if (failed != 7u) suspend::can_resume(suspend::audio);
    if (!failed) monitor(nullptr);
}

} // namespace

void init() noexcept {
    if (g || !uconsole::present()) return;
    auto *state = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    if (!state) return;
    mem_zero(state, sizeof(State));
    state->lock = kpi_IOLockAlloc();
    state->spin = kpi_IOSimpleLockAlloc();
    if (!state->lock || !state->spin) return;
    state->volume = state->applied = volume::kUnity;
    g = state;
    /* The jack's interrupt handler wakes this address. */
    g->event = jack_interrupts() ? static_cast<void *>(&header::board->events[uconsole::kHpDetPin])
                                 : static_cast<void *>(&g->reports);
    (void)kpi_IOCreateThread(start, nullptr);
}

} // namespace pectin::rp1_audio
