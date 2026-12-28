#pragma once

#include "vma2_kpi.hpp"
#include "volume.hpp"

// What the audio outputs share: the interface of Apple's IOAudioFamily.
namespace pectin::io_audio {

// Kernel.framework IOAudioTypes.h, with Darwin ARM64 alignment.
struct AudioFormat {
    uint32_t channels, format, representation;
    uint8_t depth, width, alignment, byte_order, mixable;
    uint32_t driver_tag;
};
struct SampleRate {
    uint32_t whole, fraction;
};
struct FormatExtension;
struct AudioDevice;
struct AudioEngine;
struct AudioEngineUserClient;
struct AudioStream;
struct AudioControl;
struct IOWorkLoop;
struct IOEventSource;
struct IOTimerEventSource;
using AudioIoFunction = IOReturn (*)(const void *, void *, uint32_t, uint32_t, const AudioFormat *, AudioStream *);
using ValueAction = IOReturn (*)(OSObject *, AudioControl *, int32_t, int32_t);
using TimerAction = void (*)(OSObject *, IOTimerEventSource *);
static_assert(sizeof(AudioFormat) == 24 && offsetof(AudioFormat, driver_tag) == 20);
static_assert(sizeof(SampleRate) == 8);

extern "C" {
extern const OSMetaClass kpi_gMetaClass_IOAudioDevice;
extern const OSMetaClass kpi_gMetaClass_IOAudioEngine;
extern const OSMetaClass kpi_gMetaClass_IOAudioStream;
extern const uint64_t kpi_vtable_IOAudioDevice[];
extern const uint64_t kpi_vtable_IOAudioEngine[];
uint32_t kpi_OSMetaClass_getClassSize(const OSMetaClass *);
void kpi_IOService_detach(IOService *, IOService *);
uint64_t kpi_mach_absolute_time();
void kpi_IOAudioDevice_ctor(AudioDevice *, const OSMetaClass *);
void kpi_IOAudioDevice_dtor(AudioDevice *);
bool kpi_IOAudioDevice_init(AudioDevice *, OSDictionary *);
bool kpi_IOAudioDevice_start(AudioDevice *, IOService *);
bool kpi_IOAudioDevice_initHardware(AudioDevice *, IOService *);
uint32_t kpi_IOAudioDevice_getPowerState(AudioDevice *);
uint32_t kpi_IOAudioDevice_getPendingPowerState(AudioDevice *);
void kpi_IOAudioDevice_setDeviceName(AudioDevice *, const char *);
void kpi_IOAudioDevice_setManufacturerName(AudioDevice *, const char *);
void kpi_IOAudioDevice_setDeviceModelName(AudioDevice *, const char *);
void kpi_IOAudioDevice_setDeviceTransportType(AudioDevice *, uint32_t);
IOReturn kpi_IOAudioDevice_activateAudioEngine(AudioDevice *, AudioEngine *);
IOTimerEventSource *kpi_IOTimerEventSource_create(uint32_t, OSObject *, TimerAction);
IOReturn kpi_IOTimerEventSource_setTimeoutMS(IOTimerEventSource *, uint32_t);
void kpi_IOTimerEventSource_cancelTimeout(IOTimerEventSource *);
IOReturn kpi_IOWorkLoop_addEventSource(IOWorkLoop *, IOEventSource *);
IOReturn kpi_IOWorkLoop_removeEventSource(IOWorkLoop *, IOEventSource *);
void kpi_IOAudioEngine_ctor(AudioEngine *, const OSMetaClass *);
void kpi_IOAudioEngine_dtor(AudioEngine *);
void kpi_IOAudioEngine_free(AudioEngine *);
bool kpi_IOAudioEngine_init(AudioEngine *, OSDictionary *);
bool kpi_IOAudioEngine_initHardware(AudioEngine *, IOService *);
uint32_t kpi_IOAudioEngine_getState(AudioEngine *);
IOWorkLoop *kpi_IOAudioEngine_getWorkLoop(const AudioEngine *);
void kpi_IOAudioEngine_stop(AudioEngine *, IOService *);
IOReturn kpi_IOAudioEngine_startAudioEngine(AudioEngine *);
IOReturn kpi_IOAudioEngine_stopAudioEngine(AudioEngine *);
IOReturn kpi_IOAudioEngine_incrementActiveUserClients(AudioEngine *);
IOReturn kpi_IOAudioEngine_decrementActiveUserClients(AudioEngine *);
IOReturn kpi_IOAudioEngine_startClient(AudioEngine *, AudioEngineUserClient *);
void kpi_IOAudioEngine_setSampleRate(AudioEngine *, const SampleRate *);
IOReturn kpi_IOAudioEngine_pauseAudioEngine(AudioEngine *);
IOReturn kpi_IOAudioEngine_resumeAudioEngine(AudioEngine *);
void kpi_IOAudioEngine_beginConfigurationChange(AudioEngine *);
void kpi_IOAudioEngine_completeConfigurationChange(AudioEngine *);
IOReturn kpi_IOAudioEngine_addAudioStream(AudioEngine *, AudioStream *);
void kpi_IOAudioEngine_setDescription(AudioEngine *, const char *);
void kpi_IOAudioEngine_setSampleOffset(AudioEngine *, uint32_t);
void kpi_IOAudioEngine_setNumSampleFramesPerBuffer(AudioEngine *, uint32_t);
void kpi_IOAudioEngine_takeTimeStamp(AudioEngine *, bool, uint64_t *);
IOReturn kpi_IOAudioEngine_eraseOutputSamples(AudioEngine *, const void *, void *, uint32_t, uint32_t,
                                             const AudioFormat *, AudioStream *);
AudioStream *kpi_IOAudioStream_alloc(const OSMetaClass *);
bool kpi_IOAudioStream_initWithAudioEngine(AudioStream *, AudioEngine *, uint32_t, uint32_t,
                                          const char *, OSDictionary *);
void kpi_IOAudioStream_setSampleBuffer(AudioStream *, void *, uint32_t);
void kpi_IOAudioStream_clearAvailableFormats(AudioStream *);
void kpi_IOAudioStream_addAvailableFormat(AudioStream *, const AudioFormat *, const SampleRate *,
                                         const SampleRate *, const AudioIoFunction *, uint32_t);
IOReturn kpi_IOAudioStream_setFormat(AudioStream *, const AudioFormat *, bool);
AudioControl *kpi_IOAudioLevelControl_createVolumeControl(int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t,
                                                         const char *, uint32_t, uint32_t);
AudioControl *kpi_IOAudioToggleControl_createMuteControl(bool, uint32_t, const char *, uint32_t, uint32_t);
void kpi_IOAudioControl_setValueChangeHandler(AudioControl *, ValueAction, OSObject *);
IOReturn kpi_IOAudioEngine_addDefaultAudioControl(AudioEngine *, AudioControl *);
}

inline constexpr uint32_t kLinearPcm = 0x6c70636d;  // 'lpcm'
inline constexpr uint32_t kSignedInt = 0x73696e74; // 'sint'
inline constexpr uint32_t kDirectionOutput = 0;
inline constexpr uint32_t kControlOutput = 0x6f757470; // 'outp'
inline constexpr uint32_t kControlAllChannels = 0;
inline constexpr char kControlAllChannelsName[] = "All Channels";
inline constexpr uint32_t kDeviceSize = 0xe0;
inline constexpr uint32_t kEngineSize = 0x118;
inline constexpr uint32_t kStreamSize = 0x150;
inline constexpr char kAudioFamily[] = "com.apple.iokit.IOAudioFamily";
// IOKit/IOReturn.h defines Offline as 0x2d7. Keep the existing shared
// alias out of this callback, since 0x2d9 means NotAttached.
inline constexpr IOReturn kPlaybackOffline = static_cast<IOReturn>(0xe00002d7u);
inline constexpr uint32_t kEngineStopped = 0;
inline constexpr uint32_t kTimerOnWorkLoop = 0xff; // kIOTimerEventSourceOptionsPriorityWorkLoop

template <typename Object>
inline void release(Object *object) noexcept {
    if (object) kpi_OSObject_release(reinterpret_cast<const OSObject *>(object));
}

inline OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
inline IOReturn add_timer(AudioEngine *engine, TimerAction action, IOTimerEventSource *&out) noexcept {
    if (out) return kIOReturnSuccess;
    auto *loop = kpi_IOAudioEngine_getWorkLoop(engine);
    if (!loop) return kIOReturnNoResources;
    auto *timer = kpi_IOTimerEventSource_create(kTimerOnWorkLoop, reinterpret_cast<OSObject *>(engine), action);
    if (!timer) return kIOReturnNoMemory;
    const IOReturn ret = kpi_IOWorkLoop_addEventSource(loop, reinterpret_cast<IOEventSource *>(timer));
    if (ret == kIOReturnSuccess) out = timer;
    else release(timer);
    return ret;
}

inline void remove_timer(AudioEngine *engine, IOTimerEventSource *&timer) noexcept {
    if (!timer) return;
    kpi_IOTimerEventSource_cancelTimeout(timer);
    auto *loop = kpi_IOAudioEngine_getWorkLoop(engine);
    (void)kpi_IOWorkLoop_removeEventSource(loop, reinterpret_cast<IOEventSource *>(timer));
    release(timer);
    timer = nullptr;
}

inline bool add_control(AudioEngine *engine, AudioControl *control, ValueAction changed) noexcept {
    if (!control) return false;
    kpi_IOAudioControl_setValueChangeHandler(control, changed, reinterpret_cast<OSObject *>(engine));
    const bool ok = kpi_IOAudioEngine_addDefaultAudioControl(engine, control) == kIOReturnSuccess;
    release(control);
    return ok;
}

// None of these outputs has a volume of its own. The driver scales the samples.
inline bool add_volume_controls(AudioEngine *engine, ValueAction volume_changed, ValueAction mute_changed) noexcept {
    return add_control(engine, kpi_IOAudioLevelControl_createVolumeControl(
                           volume::kMaxLevel, 0, volume::kMaxLevel, volume::kMinDecibels, 0,
                           kControlAllChannels, kControlAllChannelsName, 0, kControlOutput), volume_changed) &&
           add_control(engine, kpi_IOAudioToggleControl_createMuteControl(
                           false, kControlAllChannels, kControlAllChannelsName, 1, kControlOutput), mute_changed);
}

// The speaker of each channel, as numbered in IOAudioTypes.h.
inline void set_speakers(AudioEngine *engine, uint32_t channels) noexcept {
    constexpr uint8_t labels[] = {1, 2, 3, 4, 5, 6, 33, 34};
    if (channels > sizeof(labels)) return;
    auto *list = kpi_OSArray_withCapacity(channels);
    if (!list) return;
    for (uint32_t channel = 0; channel < channels; ++channel) {
        auto *label = kpi_OSNumber_withNumber(labels[channel], 32);
        if (label) (void)kpi_OSArray_setObject(list, label);
        release(label);
    }
    (void)kpi_IORegistryEntry_setPropObj(engine, "IOAudioEngineOutputChannelLayout", reinterpret_cast<OSObject *>(list));
    release(list);
}

// Load IOAudioFamily and derive the two classes of an output from it.
inline bool register_classes(CustomMetaClass &device, const char *device_name, uint64_t *&device_vtable,
                             CustomMetaClass &engine, const char *engine_name, uint64_t *&engine_vtable) noexcept {
    klog("[pectin:audio] IOAudioFamily before load: device=0x%x engine=0x%x stream=0x%x\n",
         kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioDevice),
         kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioEngine),
         kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioStream));
    // The kernel collection contains the classes even before the kext initializes them.
    const int load_rc = kpi_OSKextLoadKextWithIdentifier(kAudioFamily);
    const uint32_t device_size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioDevice);
    const uint32_t engine_size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioEngine);
    const uint32_t stream_size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioStream);
    klog("[pectin:audio] IOAudioFamily load rc=0x%x: device=0x%x engine=0x%x stream=0x%x\n",
         load_rc, device_size, engine_size, stream_size);
    if (load_rc != 0 || device_size != kDeviceSize || engine_size != kEngineSize ||
        stream_size != kStreamSize) return false;
    // Register the injected subclasses against their initialized parent kext.
    void *mod = kpi_OSMetaClass_preModLoad(kAudioFamily);
    if (!mod) {
        klog("[pectin:audio] IOAudioFamily preModLoad failed\n");
        return false;
    }
    const bool classes = device.init(device_name, &kpi_gMetaClass_IOAudioDevice, kDeviceSize, no_factory) &&
                         engine.init(engine_name, &kpi_gMetaClass_IOAudioEngine, kEngineSize, no_factory);
    const int post_rc = kpi_OSMetaClass_postModLoad(mod);
    klog("[pectin:audio] IOAudioFamily postModLoad rc=0x%x subclasses=%u\n", post_rc, classes ? 1u : 0u);
    if (post_rc != 0 || !classes) return false;
    device_vtable = clone_vtable(kpi_vtable_IOAudioDevice, kpi::kVtableSlotsIOAudioDevice);
    engine_vtable = clone_vtable(kpi_vtable_IOAudioEngine, kpi::kVtableSlotsIOAudioEngine);
    if (!device_vtable || !engine_vtable) {
        klog("[pectin:audio] IOAudioFamily vtable allocation failed\n");
        return false;
    }
    return true;
}

} // namespace pectin::io_audio
