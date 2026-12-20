#include "audio.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

namespace ecwcli {
namespace {

std::string narrowWide(const wchar_t* text)
{
    if (text == nullptr)
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0,
                                           nullptr, nullptr);
    if (needed <= 1)
        return {};
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

class WaveOutStream final : public AudioStream {
public:
    WaveOutStream(HWAVEOUT handle, int sampleRate, int prebufferMs)
        : handle_(handle)
        , sampleRate_(sampleRate)
    {
        for (auto& slot : slots_) {
            slot.data.assign(kSlotFrames * 2, 0);
            slot.header = {};
            slot.header.lpData = reinterpret_cast<LPSTR>(slot.data.data());
            slot.header.dwBufferLength = 0;
        }
        const long long frames = static_cast<long long>(sampleRate)
            * std::max(0, prebufferMs) / 1000;
        prebufferFrames_ = static_cast<std::size_t>(std::max(0LL, frames));
        if (prebufferFrames_ > 0
            && waveOutPause(handle_) == MMSYSERR_NOERROR) {
            paused_ = true;
        }
    }

    ~WaveOutStream() override
    {
        close();
    }

    void write(const std::int16_t* samples, std::size_t sampleCount) override
    {
        if (handle_ == nullptr || sampleCount == 0)
            return;
        const std::size_t totalFrames = sampleCount / 2;
        std::size_t offsetFrames = 0;
        while (offsetFrames < totalFrames) {
            const std::size_t chunkFrames = std::min(kSlotFrames,
                                                     totalFrames - offsetFrames);
            auto& slot = slots_[nextSlot_];
            if (slot.inQueue) {
                if (paused_)
                    restart();
                waitSlot(slot);
            }
            std::memcpy(slot.data.data(),
                        samples + offsetFrames * 2,
                        chunkFrames * 2 * sizeof(std::int16_t));
            if (slot.prepared) {
                waveOutUnprepareHeader(handle_, &slot.header, sizeof(WAVEHDR));
                slot.prepared = false;
            }
            slot.header = {};
            slot.header.lpData = reinterpret_cast<LPSTR>(slot.data.data());
            slot.header.dwBufferLength =
                static_cast<DWORD>(chunkFrames * 2 * sizeof(std::int16_t));
            slot.header.dwBytesRecorded = slot.header.dwBufferLength;
            if (waveOutPrepareHeader(handle_, &slot.header, sizeof(WAVEHDR))
                != MMSYSERR_NOERROR) {
                throw std::runtime_error("waveOutPrepareHeader failed");
            }
            slot.prepared = true;
            slot.inQueue = true;
            const MMRESULT result = waveOutWrite(handle_, &slot.header,
                                                 sizeof(WAVEHDR));
            if (result != MMSYSERR_NOERROR) {
                slot.inQueue = false;
                throw std::runtime_error("waveOutWrite failed");
            }
            if (paused_) {
                queuedFrames_ += chunkFrames;
                if (queuedFrames_ >= prebufferFrames_)
                    restart();
            }
            nextSlot_ = (nextSlot_ + 1) % kSlots;
            offsetFrames += chunkFrames;
        }
    }

    void close() override
    {
        if (handle_ == nullptr)
            return;
        if (paused_) {
            bool anyQueued = false;
            for (const auto& slot : slots_)
                anyQueued = anyQueued || slot.inQueue;
            if (anyQueued)
                restart();
            else
                paused_ = false;
        }
        drain();
        waveOutReset(handle_);
        for (auto& slot : slots_) {
            if (slot.prepared) {
                waveOutUnprepareHeader(handle_, &slot.header,
                                       sizeof(WAVEHDR));
                slot.prepared = false;
            }
            slot.inQueue = false;
        }
        waveOutClose(handle_);
        handle_ = nullptr;
    }

private:
    // Large enough to absorb scheduler jitter while the loop paces in real
    // time; write() blocks (device backpressure) once all slots are queued.
    static constexpr int kSlots = 32;
    static constexpr std::size_t kSlotFrames = 4096;

    struct Slot {
        WAVEHDR header {};
        std::vector<std::int16_t> data;
        bool prepared = false;
        bool inQueue = false;
    };

    void restart()
    {
        if (!paused_ || handle_ == nullptr)
            return;
        waveOutRestart(handle_);
        paused_ = false;
        queuedFrames_ = 0;
    }

    void drain()
    {
        const auto deadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(2000);
        for (;;) {
            bool anyQueued = false;
            for (auto& slot : slots_) {
                if (!slot.inQueue)
                    continue;
                const auto flags = *reinterpret_cast<volatile DWORD*>(
                    &slot.header.dwFlags);
                if ((flags & WHDR_DONE) != 0 || (flags & WHDR_INQUEUE) == 0)
                    slot.inQueue = false;
                else
                    anyQueued = true;
            }
            if (!anyQueued || std::chrono::steady_clock::now() >= deadline)
                break;
            Sleep(1);
        }
    }

    void waitSlot(Slot& slot)
    {
        if (slot.inQueue) {
            for (;;) {
                const auto flags = *reinterpret_cast<volatile DWORD*>(
                    &slot.header.dwFlags);
                if ((flags & WHDR_DONE) != 0 || (flags & WHDR_INQUEUE) == 0)
                    break;
                Sleep(1);
            }
            slot.inQueue = false;
        }
    }

    HWAVEOUT handle_ = nullptr;
    int sampleRate_ = 22050;
    Slot slots_[kSlots];
    int nextSlot_ = 0;
    std::size_t prebufferFrames_ = 0;
    std::size_t queuedFrames_ = 0;
    bool paused_ = false;
};

std::optional<HWAVEOUT> openWaveOutDevice(UINT deviceId, int rate)
{
    WAVEFORMATEX format {};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = static_cast<DWORD>(rate);
    format.wBitsPerSample = 16;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = static_cast<DWORD>(rate * 4);
    format.cbSize = 0;
    HWAVEOUT handle = nullptr;
    const MMRESULT result = waveOutOpen(&handle, deviceId, &format, 0, 0,
                                        CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR)
        return std::nullopt;
    return handle;
}

} // namespace

std::vector<AudioDevice> listAudioDevices()
{
    std::vector<AudioDevice> devices;
    const UINT count = waveOutGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        WAVEOUTCAPSW caps {};
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR)
            continue;
        if (caps.wChannels < 2)
            continue;
        AudioDevice device;
        device.index = static_cast<int>(devices.size());
        device.id = std::to_string(i);
        device.name = narrowWide(caps.szPname);
        device.defaultRate = 22050;
        device.isDefault = (i == 0);
        devices.push_back(std::move(device));
    }
    return devices;
}

bool selectAudioDevice(const std::string& spec, AudioDevice& out,
                       std::string& error)
{
    const auto devices = listAudioDevices();
    if (devices.empty()) {
        error = "No 2-channel audio output devices found";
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
    error = "No stereo audio output matches '" + text + "'; use --list-devices";
    return false;
}

std::unique_ptr<AudioStream> openAudioStream(
    const AudioDevice& device, std::optional<int> requestedRate,
    int& actualRate, std::string& error, int prebufferMs)
{
    UINT deviceId = WAVE_MAPPER;
    try {
        deviceId = static_cast<UINT>(std::stoul(device.id));
    } catch (...) {
        deviceId = WAVE_MAPPER;
    }
    std::vector<int> rates;
    if (requestedRate)
        rates.push_back(*requestedRate);
    else
        rates = { 22050, 48000, 44100, 96000 };
    for (int rate : rates) {
        const auto opened = openWaveOutDevice(deviceId, rate);
        if (opened) {
            actualRate = rate;
            return std::make_unique<WaveOutStream>(*opened, rate, prebufferMs);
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
