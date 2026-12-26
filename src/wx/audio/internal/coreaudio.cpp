#ifdef __APPLE__
#include "wx/audio/internal/coreaudio.h"
#include "wx/audio/internal/macos-io-cycle.h"

// === LOGALL writes very detailed informations to vba-trace.log ===
// #define LOGALL

// on win32 and mac, pointer typedefs only happen with AL_NO_PROTOTYPES
// on mac, ALC_NO_PROTOTYPES as well

// #define AL_NO_PROTOTYPES 1

// on mac, alc pointer typedefs ony happen for ALC if ALC_NO_PROTOTYPES
// unfortunately, there is a bug in the system headers (use of ALCvoid when
// void should be used; shame on Apple for introducing this error, and shame
// on Creative for making a typedef to void in the first place)
// #define ALC_NO_PROTOTYPES 1

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <AudioToolbox/AudioToolbox.h>
#include <stdlib.h>
#include <memory.h>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <vector>

#include <wx/arrstr.h>
#include <wx/log.h>
#include <wx/translation.h>
#include <wx/utils.h>

#include "core/base/sound_driver.h"
#include "core/base/check.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaSound.h"
#include "core/base/ringbuffer.h"
#include "wx/config/option-proxy.h"
#include "core/gba/gba.h"
#include "wx/emulators.h"

#ifndef kAudioObjectPropertyElementMain
#define kAudioObjectPropertyElementMain kAudioObjectPropertyElementMaster
#endif

#ifndef LOGALL
// replace logging functions with comments
#ifdef winlog
#undef winlog
#endif
// https://stackoverflow.com/a/1306690/262458
#define winlog(x, ...) \
    do {               \
    } while (0)
#define debugState()  //
#endif

extern int emulating;

namespace audio {
namespace internal {

namespace {

static const AudioObjectPropertyAddress devlist_address = {
    kAudioHardwarePropertyDevices,
    kAudioObjectPropertyScopeGlobal,
    kAudioObjectPropertyElementMain
};

const AudioObjectPropertyAddress addr = {
    kAudioDevicePropertyStreamConfiguration,
    kAudioDevicePropertyScopeOutput,
    kAudioObjectPropertyElementMain
};

const AudioObjectPropertyAddress nameaddr = {
    kAudioObjectPropertyName,
    kAudioDevicePropertyScopeOutput,
    kAudioObjectPropertyElementMain
};

static const AudioObjectPropertyAddress alive_address = {
    kAudioDevicePropertyDeviceIsAlive,
    kAudioObjectPropertyScopeGlobal,
    kAudioObjectPropertyElementMain
};

class CoreAudioAudio : public SoundDriver {
public:
    CoreAudioAudio();
    ~CoreAudioAudio() override;
    
    bool init(long sampleRate) override;                  // initialize the sound buffer queue
    void deinit();
    void setThrottle(unsigned short throttle_) override;  // set game speed
    void pause() override;                                // pause the secondary sound buffer
    void reset() override;   // stop and reset the secondary sound buffer
    void resume() override;  // play/resume the secondary sound buffer
    void write(uint16_t* finalWave, int length) override;  // write the emulated sound to a sound buffer

    AudioStreamBasicDescription description;
    AudioQueueBufferRef *buffers = NULL;
    AudioQueueRef audioQueue = NULL;
    AudioDeviceID device = 0;
    uint16_t current_rate = 0;
    int current_buffer = 0;
    int filled_buffers = 0;
    int soundBufferLen = 0;
    std::mutex buffer_mutex;
    std::condition_variable buffer_ready;
    std::vector<bool> buffer_pending;

private:
    AudioDeviceID GetCoreAudioDevice(wxString name);
    void setBuffer(uint16_t* finalWave, int length);
    void primeSilence();
    bool queueRanAhead();
    void restartQueue();
    std::vector<uint16_t> silence_;
    // Frames enqueued since the queue last started: where its clock should be
    // once they have all played.
    double queued_frames_ = 0;

    bool initialized = false;
};

static void PlaybackBufferReadyCallback(void *inUserData, AudioQueueRef inAQ, AudioQueueBufferRef inBuffer)
{
    auto* cadevice = static_cast<CoreAudioAudio*>(inUserData);
    (void)inAQ;
    std::lock_guard<std::mutex> lock(cadevice->buffer_mutex);
    if (!cadevice->buffers) return;
    for (size_t i = 0; i < cadevice->buffer_pending.size(); ++i) {
        if (cadevice->buffers[i] != inBuffer) continue;
        if (cadevice->buffer_pending[i]) {
            inBuffer->mAudioDataByteSize = 0;
            cadevice->buffer_pending[i] = false;
            --cadevice->filled_buffers;
            cadevice->buffer_ready.notify_one();
        }
        return;
    }
}

static OSStatus DeviceAliveNotification(AudioObjectID devid, UInt32 num_addr, const AudioObjectPropertyAddress *addrs, void *data)
{
    CoreAudioAudio *cadevice = (CoreAudioAudio *)data;
    UInt32 alive = 1;
    UInt32 size = sizeof(alive);
    const OSStatus error = AudioObjectGetPropertyData(devid, addrs, 0, NULL, &size, &alive);
    (void)num_addr;
    
    bool dead = false;
    if (error == kAudioHardwareBadDeviceError) {
        dead = true; // device was unplugged.
    } else if ((error == kAudioHardwareNoError) && (!alive)) {
        dead = true; // device died in some other way.
    }
    
    if (dead) {
        cadevice->reset();
    }
    
    return noErr;
}

AudioDeviceID CoreAudioAudio::GetCoreAudioDevice(wxString name)
{
    uint32_t size = 0;
    AudioDeviceID dev = 0;
    AudioDeviceID *devs = NULL;
    AudioBufferList *buflist = NULL;
    OSStatus result = 0;
    CFStringRef cfstr = NULL;

    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devlist_address, 0, NULL, &size) != kAudioHardwareNoError) {
        return 0;
    } else if ((devs = (AudioDeviceID *)malloc(size)) == NULL) {
        return 0;
    } else if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devlist_address, 0, NULL, &size, devs) != kAudioHardwareNoError) {
        free(devs);
        return 0;
    }

    const UInt32 total_devices = (UInt32) (size / sizeof(AudioDeviceID));
    for (UInt32 i = 0; i < total_devices; i++)
    {
        if (AudioObjectGetPropertyDataSize(devs[i], &addr, 0, NULL, &size) != noErr) {
            continue;
        } else if ((buflist = (AudioBufferList *)malloc(size)) == NULL) {
            continue;
        }

        result = AudioObjectGetPropertyData(devs[i], &addr, 0, NULL, &size, buflist);

        if (result != noErr) {
            free(buflist);

            continue;
        }

        if (buflist->mNumberBuffers == 0) {
            free(buflist);

            continue;
        }

        size = sizeof(CFStringRef);

        if (AudioObjectGetPropertyData(devs[i], &nameaddr, 0, NULL, &size, &cfstr) != kAudioHardwareNoError) {
            free(buflist);

            continue;
        }

        CFIndex len = CFStringGetMaximumSizeForEncoding(CFStringGetLength(cfstr), kCFStringEncodingUTF8);
        const char *device_name_cstr = (const char *)malloc(len + 1);
        CFStringGetCString(cfstr, (char *)device_name_cstr, len + 1, kCFStringEncodingUTF8);

        if (device_name_cstr != NULL)
        {
            const wxString device_name(device_name_cstr, wxConvLibc);
            if (device_name == name) {
                dev = devs[i];
                free(devs);
                free(buflist);
                free((void *)device_name_cstr);
                CFRelease(cfstr);

                return dev;
            }
        }

        free(buflist);
        free((void *)device_name_cstr);
        CFRelease(cfstr);
    }

    free(devs);

    return 0;
}

CoreAudioAudio::CoreAudioAudio():
current_rate(static_cast<unsigned short>(coreOptions.EffectiveThrottle())),
initialized(false)
{}

void CoreAudioAudio::deinit() {
    if (!initialized)
        return;

    initialized = false;

    if (device != 0) {
        AudioObjectRemovePropertyListener(device, &alive_address, DeviceAliveNotification, this);
        device = 0;
    }

    // Idiomatic CoreAudio cleanup order:
    // 1. Stop the queue (blocks until callbacks complete)
    // 2. Free buffers explicitly
    // 3. Dispose queue

    // Stop the audio queue first and wait for all callbacks to complete
    if (audioQueue != NULL) {
        AudioQueueStop(audioQueue, TRUE);  // TRUE = immediate/synchronous stop
    }

    // Set buffers to NULL so any straggling callbacks will see it and return early
    AudioQueueBufferRef *buffers_to_free = buffers;
    buffers = NULL;

    // Free all allocated buffers
    if (buffers_to_free != NULL) {
        for (size_t i = 0; i < buffer_pending.size(); i++) {
            if (buffers_to_free[i] != NULL) {
                AudioQueueFreeBuffer(audioQueue, buffers_to_free[i]);
                buffers_to_free[i] = NULL;
            }
        }
        free(buffers_to_free);
    }

    // Finally dispose the queue itself
    if (audioQueue != NULL) {
        AudioQueueDispose(audioQueue, TRUE);  // TRUE = synchronous dispose
        audioQueue = NULL;
    }

    current_buffer = 0;
    filled_buffers = 0;
    buffer_pending.clear();
    buffer_ready.notify_all();
}

CoreAudioAudio::~CoreAudioAudio() {
    deinit();
}

static bool AssignDeviceToAudioQueue(CoreAudioAudio *cadevice)
{
    const AudioObjectPropertyAddress prop = {
        kAudioDevicePropertyDeviceUID,
        kAudioDevicePropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };

    OSStatus result;
    CFStringRef devuid;
    UInt32 devuidsize = sizeof(devuid);
    result = AudioObjectGetPropertyData(cadevice->device, &prop, 0, NULL, &devuidsize, &devuid);

    if (result != noErr) {
        return false;
    }

    result = AudioQueueSetProperty(cadevice->audioQueue, kAudioQueueProperty_CurrentDevice, &devuid, devuidsize);

    CFRelease(devuid);  // Release devuid; we're done with it and AudioQueueSetProperty should have retained if it wants to keep it.

    return (bool)(result == noErr);
}

static bool PrepareDevice(CoreAudioAudio *cadevice)
{
    const AudioDeviceID devid = cadevice->device;
    OSStatus result = noErr;
    UInt32 size = 0;
    
    AudioObjectPropertyAddress addr = {
        0,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    
    UInt32 alive = 0;
    size = sizeof(alive);
    addr.mSelector = kAudioDevicePropertyDeviceIsAlive;
    addr.mScope = kAudioDevicePropertyScopeOutput;
    result = AudioObjectGetPropertyData(devid, &addr, 0, NULL, &size, &alive);
    
    if (result != noErr) {
        return false;
    }
    
    if (!alive) {
        return false;
    }
    
    // some devices don't support this property, so errors are fine here.
    pid_t pid = 0;
    size = sizeof(pid);
    addr.mSelector = kAudioDevicePropertyHogMode;
    addr.mScope = kAudioDevicePropertyScopeOutput;
    result = AudioObjectGetPropertyData(devid, &addr, 0, NULL, &size, &pid);
    if ((result == noErr) && (pid != -1)) {
        return false;
    }
    
    return true;
}

bool CoreAudioAudio::init(long sampleRate) {
    OSStatus result = 0;

    if (initialized) {
        deinit();
    }

    AudioChannelLayout layout;
    memset(&layout, 0, sizeof(layout));

    const wxString device_name = OPTION(kSoundAudioDevice);
    const bool use_default_device = (device_name.IsEmpty() || device_name == _("Default device"));

    if (!use_default_device) {
        device = GetCoreAudioDevice(device_name);

        if (device == 0) {
            wxLogError(_("Could not get CoreAudio device"));
            return false;
        }
    } else {
        device = 0;
    }

    description.mFormatID = kAudioFormatLinearPCM;
    description.mFormatFlags = kLinearPCMFormatFlagIsPacked;
    description.mFormatFlags |= kLinearPCMFormatFlagIsSignedInteger;
    description.mChannelsPerFrame = 2;
    description.mBitsPerChannel = 16;
    description.mSampleRate = current_rate ? static_cast<UInt32>(sampleRate * (current_rate / 100.0)) : static_cast<UInt32>(sampleRate);
    description.mFramesPerPacket = 1;
    description.mBytesPerFrame = description.mChannelsPerFrame * (description.mBitsPerChannel / 8);
    description.mBytesPerPacket = description.mBytesPerFrame * description.mFramesPerPacket;

    soundBufferLen = (sampleRate / 60) * description.mBytesPerPacket;

    if (!use_default_device) {
        PrepareDevice(this);
        AudioObjectAddPropertyListener(device, &alive_address, DeviceAliveNotification, this);
    }

    result = AudioQueueNewOutput(&description, PlaybackBufferReadyCallback, this, NULL, NULL, 0, &audioQueue);

    if (result != noErr) {
        return false;
    }

    if (!use_default_device) {
        AssignDeviceToAudioQueue(this);
    }

    layout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
    result = AudioQueueSetProperty(audioQueue, kAudioQueueProperty_ChannelLayout, &layout, sizeof(layout));

    if (result != noErr) {
        return false;
    }

    // A buffer is one write(), 1/60 s of the emulator's sound, which plays faster when the
    // throttle is up: at 200 % the configured three buffers were 25 ms of real time instead
    // of 50, and a frame or two that ran late at 120 fps drained the queue, which then
    // never caught up -- seconds of sound cut to pieces, where SDL and OpenAL, which buffer
    // more behind their queues, played on. So the count grows with the throttle, keeping
    // the queue as long in real time as the option says; the buffers stay a frame each,
    // so the emulator is still paced a frame at a time.
    //
    // Above full speed the queue is also never shorter than 100 ms. There the emulator has
    // less time a frame -- 8.3 ms at 200 %, nearly all of it taken with DLSS NR -- and a
    // heavy second falls behind: 50 ms still ran dry for a second at a time, where SDL and
    // OpenAL, with their mixers' buffering behind the queue, did not. At full speed and
    // below the option alone decides, so the sound's latency there is what it was.
    {
        const int buffers = OPTION(kSoundBuffers);
        const int rate = current_rate > 100 ? current_rate : 100;
        int count = (buffers * rate + 99) / 100;
        if (rate > 100)
            count = std::max(count, (6 * rate + 99) / 100);  // 100 ms of 1/60 s buffers
        buffer_pending.assign(static_cast<size_t>(count), false);
    }
    buffers = (AudioQueueBufferRef *)calloc(buffer_pending.size(), sizeof(AudioQueueBufferRef));

    for (size_t i = 0; i < buffer_pending.size(); i++) {
        result = AudioQueueAllocateBuffer(audioQueue, soundBufferLen, &buffers[i]);

        if (result != noErr) {
            wxLogError(_("Failed to allocate CoreAudio buffer %d: error %d"), i, (int)result);
            return false;
        }

        // Initialize buffer with silence and set size to 0 (empty, ready for write())
        memset(buffers[i]->mAudioData, 0x00, buffers[i]->mAudioDataBytesCapacity);
        buffers[i]->mAudioDataByteSize = 0;
    }

    // Space the queue's buffers evenly in time (SetMacosIoCycle).
    audio::internal::SetMacosIoCycle(
        use_default_device ? audio::internal::MacosOutputDevice(wxString()) : device,
        soundBufferLen / description.mBytesPerFrame, static_cast<UInt32>(description.mSampleRate));

    queued_frames_ = 0;
    result = AudioQueueStart(audioQueue, NULL);

    if (result != noErr) {
        wxLogError(_("Failed to start CoreAudio queue: error %d"), (int)result);
        return false;
    }

    return initialized = true;
}

void CoreAudioAudio::setThrottle(unsigned short throttle_) {
    if (!initialized)
        return;
    
    if (throttle_ == 0)
        throttle_ = 200;

    current_rate = throttle_;
    reset();
}

void CoreAudioAudio::resume() {
    if (!initialized)
        return;
    
    AudioQueueStart(audioQueue, NULL);

    winlog("CoreAudioAudio::resume\n");
}

void CoreAudioAudio::pause() {
    if (!initialized)
        return;
    
    AudioQueuePause(audioQueue);
    
    winlog("CoreAudioAudio::pause\n");
}

void CoreAudioAudio::reset() {
    if (!initialized)
        return;
    
    winlog("CoreAudioAudio::reset\n");
    
    init(soundGetSampleRate());
}

void CoreAudioAudio::setBuffer(uint16_t* finalWave, int length) {
    AudioQueueBufferRef this_buf = nullptr;
    size_t index = 0;
    bool enqueue = false;
    {
        std::lock_guard<std::mutex> lock(buffer_mutex);
        index = current_buffer;
        this_buf = buffers[index];
        const int available = this_buf->mAudioDataBytesCapacity - this_buf->mAudioDataByteSize;
        length = std::min(length, available);
        if (length <= 0) return;
        memcpy(static_cast<uint8_t*>(this_buf->mAudioData) + this_buf->mAudioDataByteSize,
               finalWave, length);
        this_buf->mAudioDataByteSize += length;
        if (this_buf->mAudioDataByteSize == this_buf->mAudioDataBytesCapacity) {
            // Register ownership BEFORE enqueue: a fast callback can otherwise
            // complete before the producer increments its pending-buffer count.
            buffer_pending[index] = true;
            ++filled_buffers;
            current_buffer = (current_buffer + 1) % buffer_pending.size();
            enqueue = true;
        }
    }
    if (enqueue) {
        // Plain FIFO playback is sufficient. Scheduling at a cached AudioTimeStamp
        // from the previous-rate queue can put new buffers seconds into the future.
        const OSStatus status = AudioQueueEnqueueBuffer(audioQueue, this_buf, 0, nullptr);
        if (status == noErr) {
            queued_frames_ += static_cast<double>(this_buf->mAudioDataByteSize) /
                              description.mBytesPerFrame;
        } else {
            std::lock_guard<std::mutex> lock(buffer_mutex);
            if (buffer_pending[index]) {
                buffer_pending[index] = false;
                --filled_buffers;
            }
            this_buf->mAudioDataByteSize = 0;
            buffer_ready.notify_one();
        }
    }
}

// Whether the queue's clock has run on past the sound it was given: more than two
// buffers further than everything enqueued since it started.
bool CoreAudioAudio::queueRanAhead() {
    AudioTimeStamp now = {};
    if (AudioQueueGetCurrentTime(audioQueue, nullptr, &now, nullptr) != noErr ||
        !(now.mFlags & kAudioTimeStampSampleTimeValid))
        return false;
    const double buffer_frames =
        static_cast<double>(soundBufferLen) / description.mBytesPerFrame;
    return now.mSampleTime > queued_frames_ + 2 * buffer_frames;
}

// Starts the queue's clock over. Only with no buffer enqueued, so no callback can
// come late for one.
void CoreAudioAudio::restartQueue() {
    AudioQueueStop(audioQueue, TRUE);
    queued_frames_ = 0;
    AudioQueueStart(audioQueue, nullptr);
}

// Tops the queue up with silence to one buffer short of full: where write() keeps it.
void CoreAudioAudio::primeSilence() {
    for (;;) {
        int room = 0;
        {
            std::lock_guard<std::mutex> lock(buffer_mutex);
            if (!buffers || filled_buffers + 1 >= static_cast<int>(buffer_pending.size()) ||
                buffer_pending[current_buffer])
                return;
            const AudioQueueBufferRef buf = buffers[current_buffer];
            room = static_cast<int>(buf->mAudioDataBytesCapacity - buf->mAudioDataByteSize);
        }
        if (room <= 0)
            return;
        silence_.assign(room / sizeof(uint16_t) + 1, 0);
        setBuffer(silence_.data(), room);  // fills the buffer, which enqueues it
    }
}

void CoreAudioAudio::write(uint16_t* finalWave, int length) {
    if (!initialized) return;

    // The queue paces the emulator: write() waits while every buffer is pending. When the
    // emulator has not kept up -- a live window resize, the fullscreen animation, anything
    // that holds the event loop, or a filter it runs at 30 fps with -- the queue runs dry,
    // and its clock runs on without it. A buffer enqueued after that is late by all the
    // time the queue had nothing, and is played short or not at all: it comes back at
    // once, write() never waits, and the game runs faster than full speed until it has
    // made up every second it lost. After a minute at 30 fps, switching xBRZ 9x with DLSS
    // NR down to 6x ran the game at 100 fps for minutes. The gap is in the sound already,
    // so start the queue's clock over and fill the queue with silence, and the game goes
    // on at its own rate. Only when the queue has run on past what it was given, though: a
    // frame or two that ran late is made up by catching up, as it always was.
    //
    // Fast-forward, an unthrottled speed and a GBA joybus link are not paced by the
    // queue, as in the other drivers: write() takes what fits and drops the rest, and
    // the emulator runs on. Waiting here held a fast-forward to the queue's rate, the
    // nine frames in ten it skips included: 5 fps on the screen and no faster.
    const bool paced = !coreOptions.speedup && coreOptions.EffectiveThrottle() && !CurrentGBA().gba_joybus_active;
    bool drained;
    {
        std::lock_guard<std::mutex> lock(buffer_mutex);
        drained = filled_buffers == 0;
    }
    if (drained && paced && queueRanAhead()) {
        restartQueue();
        primeSilence();
    }
    auto* source = reinterpret_cast<uint8_t*>(finalWave);
    while (length > 0) {
        int chunk = 0;
        {
            std::unique_lock<std::mutex> lock(buffer_mutex);
            if (!paced && buffer_pending[current_buffer])
                return;
            buffer_ready.wait(lock, [this] {
                return !initialized || !buffer_pending[current_buffer];
            });
            if (!initialized) return;
            const auto buffer = buffers[current_buffer];
            chunk = std::min(length, static_cast<int>(
                buffer->mAudioDataBytesCapacity - buffer->mAudioDataByteSize));
        }
        if (chunk <= 0) return;
        setBuffer(reinterpret_cast<uint16_t*>(source), chunk);
        source += chunk;
        length -= chunk;
    }
}

}  // namespace

std::vector<AudioDevice> GetCoreAudioDevices() {
    std::vector<AudioDevice> devices;
    uint32_t size = 0;
    AudioDeviceID *devs = NULL;
    AudioBufferList *buflist = NULL;
    OSStatus result = 0;
    CFStringRef cfstr = NULL;

    devices.push_back({_("Default device"), wxEmptyString});

    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devlist_address, 0, NULL, &size) != kAudioHardwareNoError) {
        return devices;
    } else if ((devs = (AudioDeviceID *)malloc(size)) == NULL) {
        return devices;
    } else if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devlist_address, 0, NULL, &size, devs) != kAudioHardwareNoError) {
        free(devs);
        return devices;
    }

    const UInt32 total_devices = (UInt32) (size / sizeof(AudioDeviceID));
    for (UInt32 i = 0; i < total_devices; i++)
    {
        if (AudioObjectGetPropertyDataSize(devs[i], &addr, 0, NULL, &size) != noErr) {
            continue;
        } else if ((buflist = (AudioBufferList *)malloc(size)) == NULL) {
            continue;
        }

        result = AudioObjectGetPropertyData(devs[i], &addr, 0, NULL, &size, buflist);

        if (result != noErr) {
            free(buflist);

            continue;
        }

        if (buflist->mNumberBuffers == 0) {
            free(buflist);

            continue;
        }

        size = sizeof(CFStringRef);

        if (AudioObjectGetPropertyData(devs[i], &nameaddr, 0, NULL, &size, &cfstr) != kAudioHardwareNoError) {
            free(buflist);
            
            continue;
        }

        CFIndex len = CFStringGetMaximumSizeForEncoding(CFStringGetLength(cfstr), kCFStringEncodingUTF8);
        const char *name = (const char *)malloc(len + 1);
        CFStringGetCString(cfstr, (char *)name, len + 1, kCFStringEncodingUTF8);

        if (name != NULL)
        {
            const wxString device_name(name, wxConvLibc);
            devices.push_back({device_name, device_name});
        }

        free(buflist);
        free((void *)name);
        CFRelease(cfstr);
    }

    return devices;
}

std::unique_ptr<SoundDriver> CreateCoreAudioDriver() {
    winlog("newCoreAudio\n");
    return std::make_unique<CoreAudioAudio>();
}

}  // namespace internal
}  // namespace audio

#endif
