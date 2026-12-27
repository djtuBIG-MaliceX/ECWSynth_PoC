#include "audio.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <vector>

namespace ecwcli {
namespace {

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

// Devices that cannot produce audible stereo output for this CLI:
// "null" discards samples; rate-converter/DSP/channel plugins and the
// OSS/USB-stream routes are routing plugins rather than output endpoints;
// "surround*" devices are multichannel while the CLI stream is stereo.
bool isSkippedAudioDevice(const std::string& name)
{
    if (name == "null")
        return true;
    static const char* const routeOnly[] = {
        "lavrate", "samplerate", "speexrate", "speex",
        "upmix", "vdownmix", "oss", "usbstream",
    };
    for (const char* skip : routeOnly) {
        if (name == skip)
            return true;
    }
    return name.rfind("surround", 0) == 0;
}

class AlsaAudioStream final : public AudioStream {
public:
    AlsaAudioStream(snd_pcm_t* pcm, int sampleRate)
        : pcm_(pcm)
        , sampleRate_(sampleRate)
    {
    }

    ~AlsaAudioStream() override { close(); }

    void write(const std::int16_t* samples, std::size_t sampleCount) override
    {
        if (pcm_ == nullptr || sampleCount == 0)
            return;
        const std::size_t totalFrames = sampleCount / 2;
        std::size_t frames = totalFrames;
        const std::int16_t* cursor = samples;
        while (frames > 0) {
            const snd_pcm_sframes_t written = snd_pcm_writei(
                pcm_, cursor, frames);
            if (written >= 0) {
                if (written == 0) {
                    if (snd_pcm_wait(pcm_, 100) <= 0)
                        break;
                    continue;
                }
                cursor += written * 2;
                frames -= static_cast<std::size_t>(written);
                continue;
            }
            if (written == -EAGAIN) {
                // The configured device queue is full. Wait for the device to
                // consume it instead of dropping and replaying this block:
                // queue length is already bounded by prebufferMs, so waiting
                // gives backpressure without creating an audible discontinuity.
                if (snd_pcm_wait(pcm_, 100) < 0) {
                    if (snd_pcm_recover(pcm_, written, 1) != 0)
                        break;
                }
                continue;
            }
            if (written == -EPIPE) {
                if (snd_pcm_prepare(pcm_) < 0)
                    break;
                continue;
            }
            if (written == -ESTRPIPE) {
                int resumed = 0;
                while ((resumed = snd_pcm_resume(pcm_)) == -EAGAIN) {
                    if (snd_pcm_wait(pcm_, 100) < 0)
                        break;
                }
                if (resumed < 0 && snd_pcm_prepare(pcm_) < 0)
                    break;
                continue;
            }
            if (snd_pcm_recover(pcm_, static_cast<int>(written), 1) != 0) {
                // Unrecoverable error (device gone, bad stream state): stop
                // writing instead of spinning forever on the same failure.
                break;
            }
        }
    }

    void resync() override
    {
        if (pcm_ == nullptr)
            return;
        snd_pcm_drop(pcm_);
        snd_pcm_prepare(pcm_);
    }

    std::string timingInfo() const override
    {
        if (pcm_ == nullptr || sampleRate_ <= 0)
            return {};
        snd_pcm_hw_params_t* hw = nullptr;
        if (snd_pcm_hw_params_malloc(&hw) < 0)
            return {};
        std::string out;
        do {
            if (snd_pcm_hw_params_current(pcm_, hw) < 0)
                break;
            snd_pcm_uframes_t bufferFrames = 0;
            snd_pcm_uframes_t periodFrames = 0;
            if (snd_pcm_hw_params_get_buffer_size(hw, &bufferFrames) < 0
                || snd_pcm_hw_params_get_period_size(
                       hw, &periodFrames, nullptr) < 0)
                break;
            const auto toMs = [&](snd_pcm_uframes_t frames) {
                return static_cast<long long>(frames) * 1000 / sampleRate_;
            };
            out = "buffer " + std::to_string(toMs(bufferFrames))
                + " ms, period " + std::to_string(toMs(periodFrames)) + " ms";
            snd_pcm_sw_params_t* sw = nullptr;
            if (snd_pcm_sw_params_malloc(&sw) < 0)
                break;
            snd_pcm_uframes_t startFrames = 0;
            if (snd_pcm_sw_params_current(pcm_, sw) == 0
                && snd_pcm_sw_params_get_start_threshold(sw, &startFrames) == 0
                && startFrames > 0) {
                out += ", starts after ~" + std::to_string(toMs(startFrames))
                     + " ms of queued audio";
            }
            snd_pcm_sw_params_free(sw);
        } while (false);
        snd_pcm_hw_params_free(hw);
        return out;
    }

    void close() override
    {
        if (pcm_ != nullptr) {
            snd_pcm_drop(pcm_);
            snd_pcm_close(pcm_);
            pcm_ = nullptr;
        }
    }

private:
    snd_pcm_t* pcm_ = nullptr;
    int sampleRate_ = 22050;
};

bool configureRate(snd_pcm_t* pcm, int rate, int& actual, int prebufferMs)
{
    auto configureTiming = [&](snd_pcm_hw_params_t* params) -> bool {
        snd_pcm_uframes_t bufferFrames = 0;
        snd_pcm_uframes_t periodFrames = 1;
        if (snd_pcm_hw_params_get_buffer_size(params, &bufferFrames) < 0
            || snd_pcm_hw_params_get_period_size(params, &periodFrames, nullptr) < 0)
            return false;

        // Start playback only after the requested prefill is queued. Without
        // this, ALSA defaults to start_threshold=1: the first 256-frame block
        // starts a stream whose device/PulseAudio buffer is still empty, and
        // each scheduler hiccup becomes an xrun until enough backlog forms.
        const long long prebufferFrames =
            (static_cast<long long>(rate) * std::max(0, prebufferMs) + 999)
            / 1000;
        const long long capacityFrames = bufferFrames > periodFrames
            ? static_cast<long long>(bufferFrames - periodFrames) : 0;
        const long long requestedThreshold = std::max<long long>(
            prebufferFrames, periodFrames);
        const snd_pcm_uframes_t startThreshold = static_cast<snd_pcm_uframes_t>(
            std::min<long long>(requestedThreshold, capacityFrames));
        snd_pcm_sw_params_t* swParams = nullptr;
        if (snd_pcm_sw_params_malloc(&swParams) < 0)
            return false;
        bool ok = false;
        do {
            if (snd_pcm_sw_params_current(pcm, swParams) < 0)
                break;
            if (startThreshold > 0 && startThreshold <= capacityFrames
                && snd_pcm_sw_params_set_start_threshold(
                       pcm, swParams, startThreshold) < 0)
                break;
            if (snd_pcm_sw_params_set_avail_min(pcm, swParams, periodFrames) < 0)
                break;
            if (snd_pcm_sw_params(pcm, swParams) < 0)
                break;
            ok = true;
        } while (false);
        snd_pcm_sw_params_free(swParams);
        return ok;
    };

    auto apply = [&](bool constrainTiming) -> bool {
        snd_pcm_hw_params_t* params = nullptr;
        if (snd_pcm_hw_params_malloc(&params) < 0)
            return false;
        bool ok = false;
        do {
            if (snd_pcm_hw_params_any(pcm, params) < 0)
                break;
            if (snd_pcm_hw_params_set_access(
                    pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0)
                break;
            if (snd_pcm_hw_params_set_format(
                    pcm, params, SND_PCM_FORMAT_S16_LE) < 0)
                break;
            if (snd_pcm_hw_params_set_channels(pcm, params, 2) < 0)
                break;
            unsigned int chosen = static_cast<unsigned int>(rate);
            int dir = 0;
            if (snd_pcm_hw_params_set_rate_near(pcm, params, &chosen, &dir) < 0)
                break;
            if (constrainTiming) {
                // Keep the device buffer and period small: PulseAudio's ALSA
                // plugin otherwise picks a large buffer, so any queued backlog
                // after a stall becomes seconds of permanent latency.
                unsigned int periodUs = 10000;
                int periodDir = 0;
                if (snd_pcm_hw_params_set_period_time_near(
                        pcm, params, &periodUs, &periodDir) < 0)
                    break;
                unsigned int bufferUs =
                    static_cast<unsigned int>(std::max(prebufferMs, 30)) * 1000u;
                int bufferDir = 0;
                if (snd_pcm_hw_params_set_buffer_time_near(
                        pcm, params, &bufferUs, &bufferDir) < 0)
                    break;
            }
            if (snd_pcm_hw_params(pcm, params) < 0)
                break;
            if (!configureTiming(params))
                break;
            actual = static_cast<int>(chosen);
            ok = true;
        } while (false);
        snd_pcm_hw_params_free(params);
        return ok;
    };
    if (apply(true))
        return true;
    snd_pcm_hw_free(pcm);
    return apply(false);
}

} // namespace

std::vector<AudioDevice> listAudioDevices()
{
    std::vector<AudioDevice> outputs;
    std::vector<AudioDevice> systemDefault;
    std::vector<std::string> seenDescriptions;
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) != 0 || hints == nullptr)
        return outputs;
    for (void** hint = hints; *hint != nullptr; ++hint) {
        char* name = snd_device_name_get_hint(*hint, "NAME");
        char* desc = snd_device_name_get_hint(*hint, "DESC");
        char* ioid = snd_device_name_get_hint(*hint, "IOID");
        const std::string nameText = name ? name : "";
        const std::string ioText = ioid ? ioid : "";
        std::free(name);
        std::free(ioid);
        if (nameText.empty() || ioText == "Input"
            || isSkippedAudioDevice(nameText)) {
            std::free(desc);
            continue;
        }
        std::string description = desc && *desc ? desc : nameText;
        std::free(desc);
        const auto newline = description.find('\n');
        if (newline != std::string::npos)
            description.resize(newline);
        // hw/plughw/front/sysdefault/dmix/hdmi variants describe the same
        // physical device; keep only the first entry per description.
        bool duplicate = false;
        for (const auto& existing : seenDescriptions) {
            if (existing == description) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;
        seenDescriptions.push_back(description);
        AudioDevice device;
        device.id = nameText;
        device.name = std::move(description);
        device.defaultRate = 48000;
        device.isDefault = nameText == "default";
        if (device.isDefault)
            systemDefault.push_back(std::move(device));
        else
            outputs.push_back(std::move(device));
    }
    snd_device_name_free_hint(hints);
    // The system default goes first so --audio 0 (the default) selects a
    // device that actually produces sound.
    std::vector<AudioDevice> devices;
    devices.insert(devices.end(), systemDefault.begin(),
                   systemDefault.end());
    devices.insert(devices.end(), outputs.begin(), outputs.end());
    for (std::size_t i = 0; i < devices.size(); ++i)
        devices[i].index = static_cast<int>(i);
    return devices;
}

bool selectAudioDevice(const std::string& spec, AudioDevice& out,
                       std::string& error)
{
    const auto devices = listAudioDevices();
    if (devices.empty()) {
        error = "No audio output devices found";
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
        if (toLower(device.name).find(needle) != std::string::npos
            || toLower(device.id).find(needle) != std::string::npos) {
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
    snd_pcm_t* pcm = nullptr;
    const int openResult = snd_pcm_open(
        &pcm, device.id.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
    if (openResult < 0) {
        error = std::string("cannot open ALSA output '") + device.id
            + "': " + snd_strerror(openResult);
        return nullptr;
    }
    std::vector<int> rates;
    if (requestedRate)
        rates.push_back(*requestedRate);
    else
        rates = { 22050, 48000, 44100, 96000 };
    for (int rate : rates) {
        int chosen = 0;
        if (configureRate(pcm, rate, chosen, prebufferMs) && chosen == rate) {
            actualRate = rate;
            snd_pcm_prepare(pcm);
            return std::make_unique<AlsaAudioStream>(pcm, rate);
        }
        snd_pcm_hw_free(pcm);
    }
    snd_pcm_close(pcm);
    if (requestedRate)
        error = "Audio output does not accept " + std::to_string(*requestedRate)
            + " Hz stereo int16";
    else
        error = "No usable stereo output sample rate found";
    return nullptr;
}

} // namespace ecwcli
