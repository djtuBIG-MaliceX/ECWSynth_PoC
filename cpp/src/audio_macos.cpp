#include "audio.h"

#include <AudioToolbox/AudioQueue.h>
#include <AudioToolbox/AudioToolbox.h>
#include <Availability.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace ecwcli {
namespace {

#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 120000
constexpr AudioObjectPropertyElement kGlobalElement = kAudioObjectPropertyElementMain;
#else
constexpr AudioObjectPropertyElement kGlobalElement = kAudioObjectPropertyElementMaster;
#endif

std::string cfStringToUtf8(CFStringRef text)
{
    if (!text)
        return {};
    const CFIndex length = CFStringGetLength(text);
    const CFIndex maxBytes = CFStringGetMaximumSizeForEncoding(
        length, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(std::max<CFIndex>(maxBytes, 1)), '\0');
    if (CFStringGetCString(text, out.data(), maxBytes, kCFStringEncodingUTF8))
        out.resize(std::strlen(out.c_str()));
    else
        out.clear();
    return out;
}

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

class AudioQueueStream final : public AudioStream {
public:
    AudioQueueStream(AudioQueueRef queue, int sampleRate)
        : queue_(queue)
        , sampleRate_(sampleRate)
    {
    }

    ~AudioQueueStream() override { close(); }

    bool start()
    {
        AudioStreamBasicDescription format {};
        format.mSampleRate = static_cast<Float64>(sampleRate_);
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger
            | kLinearPCMFormatFlagIsPacked;
        format.mBitsPerChannel = 16;
        format.mChannelsPerFrame = 2;
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = 4;
        format.mBytesPerPacket = 4;
        const OSStatus create = AudioQueueNewOutput(
            &format, &AudioQueueStream::callback, this, nullptr, nullptr, 0,
            &queue_);
        if (create != noErr || queue_ == nullptr)
            return false;
        static constexpr int kBuffers = 3;
        static constexpr UInt32 kFrames = 4096;
        for (int i = 0; i < kBuffers; ++i) {
            AudioQueueBufferRef buffer = nullptr;
            if (AudioQueueAllocateBuffer(queue_, kFrames * 4, &buffer) != noErr)
                return false;
            std::memset(buffer->mAudioData, 0, kFrames * 4);
            buffer->mAudioDataByteSize = kFrames * 4;
            buffers_.push_back(buffer);
            AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr);
        }
        return AudioQueueStart(queue_, nullptr) == noErr;
    }

    void write(const std::int16_t* interleavedSamples,
               std::size_t sampleCount) override
    {
        if (closed_ || interleavedSamples == nullptr || sampleCount == 0)
            return;
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.insert(pending_.end(), interleavedSamples,
                        interleavedSamples + sampleCount);
    }

    void close() override
    {
        if (closed_)
            return;
        closed_ = true;
        if (queue_ != nullptr) {
            AudioQueueStop(queue_, true);
            AudioQueueDispose(queue_, true);
            queue_ = nullptr;
        }
        buffers_.clear();
    }

private:
    static void callback(void* userData, AudioQueueRef queue,
                         AudioQueueBufferRef buffer)
    {
        auto* self = static_cast<AudioQueueStream*>(userData);
        if (self == nullptr || queue == nullptr || buffer == nullptr)
            return;
        const std::size_t capacity = buffer->mAudioDataBytesCapacity;
        auto* destination = static_cast<std::int16_t*>(buffer->mAudioData);
        std::size_t sampleCount = 0;
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            const std::size_t wanted = capacity / sizeof(std::int16_t);
            sampleCount = std::min(wanted, self->pending_.size());
            for (std::size_t i = 0; i < sampleCount; ++i) {
                destination[i] = self->pending_.front();
                self->pending_.pop_front();
            }
        }
        if (sampleCount < capacity / sizeof(std::int16_t)) {
            std::memset(destination + sampleCount, 0,
                        capacity - sampleCount * sizeof(std::int16_t));
        }
        buffer->mAudioDataByteSize = static_cast<UInt32>(capacity);
        AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
    }

    AudioQueueRef queue_ = nullptr;
    int sampleRate_ = 44100;
    bool closed_ = false;
    std::mutex mutex_;
    std::deque<std::int16_t> pending_;
    std::vector<AudioQueueBufferRef> buffers_;
};

bool outputChannelCount(AudioDeviceID device, UInt32& channels)
{
    AudioObjectPropertyAddress address {
        kAudioDevicePropertyStreamConfiguration,
        kAudioDevicePropertyScopeOutput,
        kGlobalElement
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr
        || size == 0)
        return false;
    std::vector<std::uint8_t> storage(size);
    auto* list = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, list) != noErr)
        return false;
    channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        channels += list->mBuffers[i].mNumberChannels;
    return true;
}

} // namespace

std::vector<AudioDevice> listAudioDevices()
{
    std::vector<AudioDevice> result;
    AudioObjectPropertyAddress devicesAddress {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kGlobalElement
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devicesAddress,
                                       0, nullptr, &size) != noErr
        || size == 0)
        return result;
    const std::size_t count = size / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> ids(count);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devicesAddress,
                                   0, nullptr, &size, ids.data()) != noErr)
        return result;

    AudioDeviceID defaultDevice = 0;
    AudioObjectPropertyAddress defaultAddress {
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal,
        kGlobalElement
    };
    UInt32 defaultSize = sizeof(defaultDevice);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &defaultAddress, 0,
                               nullptr, &defaultSize, &defaultDevice);

    for (AudioDeviceID id : ids) {
        UInt32 channels = 0;
        if (!outputChannelCount(id, channels) || channels < 2)
            continue;
        CFStringRef nameRef = nullptr;
        AudioObjectPropertyAddress nameAddress {
            kAudioObjectPropertyName,
            kAudioObjectPropertyScopeGlobal,
            kGlobalElement
        };
        UInt32 nameSize = sizeof(nameRef);
        std::string name = "Audio Output";
        if (AudioObjectGetPropertyData(id, &nameAddress, 0, nullptr,
                                       &nameSize, &nameRef) == noErr
            && nameRef != nullptr) {
            name = cfStringToUtf8(nameRef);
            CFRelease(nameRef);
        }
        Float64 nominalRate = 48000.0;
        AudioObjectPropertyAddress rateAddress {
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal,
            kGlobalElement
        };
        UInt32 rateSize = sizeof(nominalRate);
        AudioObjectGetPropertyData(id, &rateAddress, 0, nullptr, &rateSize,
                                   &nominalRate);
        AudioDevice device;
        device.index = static_cast<int>(result.size());
        device.id = std::to_string(static_cast<unsigned long>(id));
        device.name = name;
        device.defaultRate = static_cast<int>(std::llround(nominalRate));
        device.isDefault = (id == defaultDevice);
        result.push_back(std::move(device));
    }
    return result;
}

bool selectAudioDevice(const std::string& spec, AudioDevice& out,
                       std::string& error)
{
    const auto devices = listAudioDevices();
    if (devices.empty()) {
        error = "No stereo audio output devices found";
        return false;
    }
    std::string text = spec;
    const auto first = text.find_first_not_of(" \t\r\n");
    const auto last = text.find_last_not_of(" \t\r\n");
    if (first == std::string::npos)
        text = "0";
    else
        text = text.substr(first, last - first + 1);
    bool digits = !text.empty();
    for (char ch : text) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            digits = false;
            break;
        }
    }
    if (digits) {
        const int index = std::stoi(text);
        for (const auto& device : devices) {
            if (device.index == index) {
                out = device;
                return true;
            }
        }
        error = "Audio output index " + std::to_string(index)
            + " out of range; use --list-devices";
        return false;
    }
    const std::string needle = toLower(text);
    for (const auto& device : devices) {
        if (toLower(device.name).find(needle) != std::string::npos) {
            out = device;
            return true;
        }
    }
    error = "No audio output matches '" + text + "'; use --list-devices";
    return false;
}

std::unique_ptr<AudioStream> openAudioStream(
    const AudioDevice& device, std::optional<int> requestedRate,
    int& actualRate, std::string& error, int prebufferMs)
{
    (void)prebufferMs;
    (void)device;
    std::vector<int> rates;
    if (requestedRate)
        rates.push_back(*requestedRate);
    else
        rates = { 22050, 48000, 44100, 96000 };
    for (int rate : rates) {
        auto stream = std::make_unique<AudioQueueStream>(nullptr, rate);
        if (stream->start()) {
            actualRate = rate;
            return stream;
        }
    }
    if (requestedRate)
        error = "Audio output does not accept " + std::to_string(*requestedRate)
            + " Hz stereo int16";
    else
        error = "No usable stereo output sample rate found";
    return nullptr;
}

} // namespace ecwcli
