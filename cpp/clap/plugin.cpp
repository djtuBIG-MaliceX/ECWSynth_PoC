#include <clap/clap.h>

#include "config.h"
#include "platform.h"

#if defined(ECW_CLAP_DIRECT_NATIVE)
#include "ecw_synth.h"
#elif defined(ECW_CLAP_WORKER_BACKEND)
#include "synth_backend.h"
#include "vxd_compiled.h"
#else
#include "vxd_compiled.h"
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ecwclap {
namespace {

constexpr const char* kPluginId = "com.ecwsynth.ecwsynth";
constexpr const char* kPluginName = "ECWSynth";
constexpr const char* kVendorName = "ECWSynth";
constexpr const char* kProductName = "Creative ECW Wavetable Synth";
constexpr const char* kPluginVersion = "1.0.0";
constexpr const char* kPluginUrl =
    "https://github.com/djtuBIG-MaliceX/ECWSynth_PoC";

constexpr int kNativeRate = 22050;
constexpr int kNativeFrames = 256;

constexpr clap_id kParamReverb = 1;
constexpr clap_id kParamChorus = 2;
constexpr clap_id kParamSpatial = 3;
constexpr clap_id kParamGain = 4;
constexpr int kNumParams = 4;

constexpr std::uint8_t kChunkMagic[8] = { 'E', 'C', 'W', 'V', 'S', 'T', '2', '\0' };
constexpr std::uint32_t kChunkVersion = 1;

std::string toLower(std::string value)
{
    for (char& ch : value)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

bool isGmReset(const std::uint8_t* data, std::size_t size)
{
    return data != nullptr && size == 6 && data[0] == 0xF0 && data[1] == 0x7E
        && data[2] < 0x80 && data[3] == 0x09
        && (data[4] == 0x01 || data[4] == 0x02 || data[4] == 0x03)
        && data[5] == 0xF7;
}

int midiLength(std::uint8_t status)
{
    const std::uint8_t high = status & 0xF0;
    if (high == 0xC0 || high == 0xD0)
        return 2;
    if (high >= 0x80 && high <= 0xE0)
        return 3;
    return 0;
}

int clampChannel(double value)
{
    if (!std::isfinite(value))
        return -1;
    const int channel = static_cast<int>(std::lround(value));
    return channel >= 0 && channel < 16 ? channel : -1;
}

int clampKey(double value)
{
    if (!std::isfinite(value))
        return -1;
    const int key = static_cast<int>(std::lround(value));
    return key >= 0 && key < 128 ? key : -1;
}

int clampVelocity(double value)
{
    if (!std::isfinite(value))
        return 0;
    return std::clamp(static_cast<int>(std::lround(value * 127.0)), 0, 127);
}

std::filesystem::path normalizePluginDirectory(const std::filesystem::path& input)
{
    std::error_code ec;
    if (input.empty())
        return ecwcli::executableDirectory();
    if (std::filesystem::is_directory(input, ec)) {
        if (input.extension() == ".clap")
            return input.parent_path();
        return input;
    }
    return input.parent_path();
}

} // namespace

#if defined(ECW_CLAP_DIRECT_NATIVE)
class ClapSynth {
public:
    ClapSynth(bool wdm, bool mappedVxd,
              const std::filesystem::path& driverPath,
              const std::filesystem::path& ecwPath,
              const std::filesystem::path&)
        : synth_(std::make_unique<ecw::Synth>(
              wdm ? ecw::DriverKind::wdm : ecw::DriverKind::vxd,
              driverPath, ecwPath,
              wdm || mappedVxd ? ecw::EngineMode::native
                               : ecw::EngineMode::decompiled))
    {
    }

    void sendMidi(std::uint32_t dword) { synth_->sendMidi(dword); }
    void renderBlock(std::int16_t* outFrames) { synth_->renderBlock(outFrames); }
    void setEffectsFlags(std::uint32_t flags) { synth_->setEffectsFlags(flags); }
    std::uint32_t effectsFlags() const { return synth_->effectsFlags(); }

private:
    std::unique_ptr<ecw::Synth> synth_;
};
#elif defined(ECW_CLAP_WORKER_BACKEND)
std::filesystem::path findClapWorker(const std::filesystem::path& pluginDirectory)
{
    if (ecwcli::getEnvironment("ECWSYNTH_NATIVE_WORKER"))
        return {};
    const std::filesystem::path relativeCandidates[] = {
        std::filesystem::path("native") / "bin" / "ecwsynth-worker.exe",
        std::filesystem::path("native") / "build" / "ecwsynth-worker.exe",
        std::filesystem::path("native") / "build" / "Release" / "ecwsynth-worker.exe",
        std::filesystem::path("driver") / "ecwsynth-worker.exe",
        std::filesystem::path("ecwsynth-worker.exe"),
    };
    for (const auto& relative : relativeCandidates) {
        if (const auto found = ecwcli::findRelativeFile(relative, pluginDirectory))
            return *found;
    }
    return {};
}

class ClapSynth {
public:
    ClapSynth(bool wdm, bool mappedVxd,
              const std::filesystem::path& driverPath,
              const std::filesystem::path& ecwPath,
              const std::filesystem::path& pluginDirectory)
    {
        if (wdm || mappedVxd) {
            worker_ = ecwcli::createSynthBackend(
                wdm ? ecwcli::DriverKind::wdm : ecwcli::DriverKind::vxd,
                ecwcli::EngineMode::native, driverPath, ecwPath,
                findClapWorker(pluginDirectory));
        } else {
            compiled_ = std::make_unique<ecw::CompiledVxdSynth>(ecwPath);
        }
    }

    ~ClapSynth()
    {
        try {
            if (worker_)
                worker_->close();
        } catch (...) {
        }
    }

    void sendMidi(std::uint32_t dword)
    {
        if (worker_)
            worker_->sendMidi(dword);
        else
            compiled_->sendMidi(dword);
    }

    void renderBlock(std::int16_t* outFrames)
    {
        if (worker_)
            worker_->renderBlock(outFrames);
        else
            compiled_->renderBlock(outFrames);
    }

    void setEffectsFlags(std::uint32_t flags)
    {
        if (worker_)
            worker_->setEffectsFlags(flags);
        else
            compiled_->setEffectsFlags(flags);
    }

    std::uint32_t effectsFlags() const
    {
        return worker_ ? worker_->effectsFlags() : compiled_->effectsFlags();
    }

private:
    std::unique_ptr<ecw::CompiledVxdSynth> compiled_;
    std::unique_ptr<ecwcli::SynthBackend> worker_;
};
#else
class ClapSynth {
public:
    ClapSynth(bool wdm, bool mappedVxd,
              const std::filesystem::path&,
              const std::filesystem::path& ecwPath,
              const std::filesystem::path&)
        : compiled_(std::make_unique<ecw::CompiledVxdSynth>(ecwPath))
    {
        if (wdm || mappedVxd) {
            throw std::runtime_error(
                "this build only supports the compiled CTAUD9X engine; "
                "original CTAUD9X.VXD/CTAUD2K.SYS driver files are unavailable "
                "on this architecture");
        }
    }

    void sendMidi(std::uint32_t dword) { compiled_->sendMidi(dword); }
    void renderBlock(std::int16_t* outFrames) { compiled_->renderBlock(outFrames); }
    void setEffectsFlags(std::uint32_t flags) { compiled_->setEffectsFlags(flags); }
    std::uint32_t effectsFlags() const { return compiled_->effectsFlags(); }

private:
    std::unique_ptr<ecw::CompiledVxdSynth> compiled_;
};
#endif

class Plugin {
public:
    Plugin(const clap_host_t* host, std::filesystem::path pluginDirectory)
        : host_(host), pluginDirectory_(std::move(pluginDirectory))
    {
        plugin_.desc = &kPluginDescriptor;
        plugin_.plugin_data = this;
        plugin_.init = &Plugin::initThunk;
        plugin_.destroy = &Plugin::destroyThunk;
        plugin_.activate = &Plugin::activateThunk;
        plugin_.deactivate = &Plugin::deactivateThunk;
        plugin_.start_processing = &Plugin::startProcessingThunk;
        plugin_.stop_processing = &Plugin::stopProcessingThunk;
        plugin_.reset = &Plugin::resetThunk;
        plugin_.process = &Plugin::processThunk;
        plugin_.get_extension = &Plugin::getExtensionThunk;
        plugin_.on_main_thread = &Plugin::onMainThreadThunk;
    }

    ~Plugin()
    {
        synth_.reset();
    }

    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    const clap_plugin_t* clapPlugin() const { return &plugin_; }
    static const clap_plugin_descriptor_t* descriptor() { return &kPluginDescriptor; }

    bool init()
    {
        if (synth_)
            return true;

        ecwcli::Config config;
        if (const auto configPath = ecwcli::findConfigFile(pluginDirectory_)) {
            std::string error;
            if (!ecwcli::loadConfig(*configPath, config, error)) {
                std::fprintf(stderr, "ECWSynth: config error in %s: %s\n",
                             ecwcli::pathToString(*configPath).c_str(),
                             error.c_str());
                config = ecwcli::Config {};
            }
        }

        if (config.reverb)
            reverb_.store(*config.reverb);
        if (config.chorus)
            chorus_.store(*config.chorus);
        if (config.spatial)
            spatial_.store(*config.spatial);
        if (config.gain)
            gain_.store(*config.gain);
        defaultReverb_ = reverb_.load();
        defaultChorus_ = chorus_.load();
        defaultSpatial_ = spatial_.load();
        defaultGain_ = gain_.load();
        if (config.samplerate) {
            hostRate_ = static_cast<double>(*config.samplerate);
            ratio_ = static_cast<double>(kNativeRate) / hostRate_;
        }

        std::string driverEnv = ecwcli::getEnvironment("ECWSYNTH_DRIVER")
            .value_or(config.driver.value_or("decompiled"));
        driverEnv = toLower(driverEnv);
        const bool wdm = driverEnv == "wdm";
        const bool explicitVxd = ecwcli::getEnvironment("ECWSYNTH_VXD").has_value()
            || config.vxd.has_value();
        const bool mappedVxd = !wdm && driverEnv == "vxd" && explicitVxd;

        auto resolveAsset = [&](const char* envName,
                                const std::optional<std::string>& configValue,
                                const char* fileName) {
            if (const auto env = ecwcli::getEnvironment(envName))
                return ecwcli::stringToPath(*env);
            if (configValue)
                return ecwcli::resolveConfigPath(config, *configValue);
            return findDriverAsset(fileName);
        };
        const auto driverPath = wdm
            ? resolveAsset("ECWSYNTH_WDM", config.wdm, "CTAUD2K.SYS")
            : (mappedVxd
                   ? resolveAsset("ECWSYNTH_VXD", config.vxd, "CTAUD9X.VXD")
                   : findDriverAsset("CTAUD9X.VXD"));
        const auto ecwPath = resolveAsset("ECWSYNTH_ECW", config.ecw, "DEFAULT.ECW");

        synth_ = std::make_unique<ClapSynth>(
            wdm, mappedVxd, driverPath, ecwPath, pluginDirectory_);
        applyEffectsLocked();
        return true;
    }

private:
    static Plugin* from(const clap_plugin_t* plugin)
    {
        return plugin ? static_cast<Plugin*>(plugin->plugin_data) : nullptr;
    }

    std::filesystem::path findDriverAsset(const char* fileName) const
    {
        const std::filesystem::path relative = std::filesystem::path("driver")
            / fileName;
        if (const auto found = ecwcli::findRelativeFile(relative, pluginDirectory_))
            return *found;
        return relative;
    }

    static bool CLAP_ABI initThunk(const clap_plugin_t* plugin)
    {
        try {
            Plugin* self = from(plugin);
            return self && self->init();
        } catch (...) {
            return false;
        }
    }

    static void CLAP_ABI destroyThunk(const clap_plugin_t* plugin)
    {
        try {
            delete from(plugin);
        } catch (...) {
        }
    }

    static bool CLAP_ABI activateThunk(const clap_plugin_t* plugin,
                                       double sampleRate,
                                       std::uint32_t,
                                       std::uint32_t)
    {
        try {
            Plugin* self = from(plugin);
            return self && self->activate(sampleRate);
        } catch (...) {
            return false;
        }
    }

    static void CLAP_ABI deactivateThunk(const clap_plugin_t* plugin)
    {
        try {
            Plugin* self = from(plugin);
            if (self)
                self->deactivate();
        } catch (...) {
        }
    }

    static bool CLAP_ABI startProcessingThunk(const clap_plugin_t*)
    {
        return true;
    }

    static void CLAP_ABI stopProcessingThunk(const clap_plugin_t*) {}

    static void CLAP_ABI resetThunk(const clap_plugin_t* plugin)
    {
        try {
            Plugin* self = from(plugin);
            if (self)
                self->reset();
        } catch (...) {
        }
    }

    static clap_process_status CLAP_ABI processThunk(
        const clap_plugin_t* plugin, const clap_process_t* process)
    {
        try {
            Plugin* self = from(plugin);
            return self ? self->process(process) : CLAP_PROCESS_ERROR;
        } catch (...) {
            return CLAP_PROCESS_ERROR;
        }
    }

    static const void* CLAP_ABI getExtensionThunk(
        const clap_plugin_t* plugin, const char* id)
    {
        Plugin* self = from(plugin);
        return self ? self->getExtension(id) : nullptr;
    }

    static void CLAP_ABI onMainThreadThunk(const clap_plugin_t*) {}

    bool activate(double sampleRate)
    {
        if (!synth_ || sampleRate <= 1000.0 || !std::isfinite(sampleRate))
            return false;
        std::lock_guard<std::mutex> lock(mutex_);
        hostRate_ = sampleRate;
        ratio_ = static_cast<double>(kNativeRate) / hostRate_;
        resetResamplerLocked();
        return true;
    }

    void deactivate()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        resetResamplerLocked();
    }

    void reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!synth_)
            return;
        resetGmLocked();
        resetResamplerLocked();
        appliedFlags_ = 0xFFFFFFFFu;
    }

    const void* getExtension(const char* id) const
    {
        if (!id)
            return nullptr;
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS))
            return &kAudioPorts;
        if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS))
            return &kNotePorts;
        if (!std::strcmp(id, CLAP_EXT_PARAMS))
            return &kParams;
        if (!std::strcmp(id, CLAP_EXT_STATE))
            return &kState;
        if (!std::strcmp(id, CLAP_EXT_TAIL))
            return &kTail;
        return nullptr;
    }

    void resetResamplerLocked()
    {
        nativePos_ = kNativeFrames;
        prevLeft_ = 0;
        prevRight_ = 0;
        currLeft_ = 0;
        currRight_ = 0;
        phase_ = 0.0;
        primed_ = false;
    }

    bool nextNativeSample(std::int16_t& left, std::int16_t& right)
    {
        if (!synth_) {
            left = 0;
            right = 0;
            return false;
        }
        if (nativePos_ >= kNativeFrames) {
            synth_->renderBlock(nativeBlock_);
            nativePos_ = 0;
        }
        left = nativeBlock_[nativePos_ * 2];
        right = nativeBlock_[nativePos_ * 2 + 1];
        ++nativePos_;
        return true;
    }

    void ensurePrimed()
    {
        if (primed_ || !synth_)
            return;
        nextNativeSample(prevLeft_, prevRight_);
        nextNativeSample(currLeft_, currRight_);
        phase_ = 0.0;
        primed_ = true;
    }

    void renderSegment(float* left, float* right, std::uint32_t count, float gain)
    {
        if (!left || count == 0 || !synth_)
            return;
        ensurePrimed();
        for (std::uint32_t i = 0; i < count; ++i) {
            const float leftValue = static_cast<float>(
                prevLeft_ + (currLeft_ - prevLeft_) * phase_);
            const float rightValue = static_cast<float>(
                prevRight_ + (currRight_ - prevRight_) * phase_);
            if (right)
                right[i] = (rightValue / 32768.0f) * gain;
            left[i] = (leftValue / 32768.0f) * gain;
            phase_ += ratio_;
            while (phase_ >= 1.0) {
                phase_ -= 1.0;
                prevLeft_ = currLeft_;
                prevRight_ = currRight_;
                nextNativeSample(currLeft_, currRight_);
            }
        }
    }

    void applyEffectsLocked()
    {
        if (!synth_)
            return;
        const std::uint32_t flags = ((std::uint32_t(reverb_.load()) & 3u) << 16)
            | ((std::uint32_t(chorus_.load()) & 3u) << 8)
            | (std::uint32_t(spatial_.load()) & 3u);
        if (flags != appliedFlags_) {
            synth_->setEffectsFlags(flags);
            appliedFlags_ = flags;
        }
    }

    void resetGmLocked()
    {
        if (!synth_)
            return;
        for (int ch = 0; ch < 16; ++ch) {
            const std::uint32_t ccStatus = 0xB0u | std::uint32_t(ch);
            const int controllers[][2] = {
                {120, 0}, {123, 0}, {121, 0}, {64, 0}, {66, 0}, {67, 0},
                {65, 0},  {1, 0},   {2, 0},   {5, 0},  {68, 0}, {69, 0},
                {7, 100}, {10, 64}, {11, 127}, {0, 0}, {32, 0},
            };
            for (const auto& cc : controllers) {
                synth_->sendMidi(ccStatus | (std::uint32_t(cc[0]) << 8)
                                 | (std::uint32_t(cc[1]) << 16));
            }
            synth_->sendMidi(0xE0u | std::uint32_t(ch) | (0x40u << 16));
            synth_->sendMidi(0xC0u | std::uint32_t(ch));
            const int rpn[][2] = {
                {101, 0}, {100, 0}, {6, 2}, {38, 0}, {101, 127}, {100, 127},
            };
            for (const auto& cc : rpn) {
                synth_->sendMidi(ccStatus | (std::uint32_t(cc[0]) << 8)
                                 | (std::uint32_t(cc[1]) << 16));
            }
        }
    }

    bool setParamById(clap_id id, double value)
    {
        if (!std::isfinite(value))
            return false;
        if (id == kParamGain) {
            gain_.store(static_cast<float>(std::clamp(value, 0.0, 1.0)));
            return true;
        }
        if (id == kParamReverb || id == kParamChorus || id == kParamSpatial) {
            const int step = std::clamp(
                static_cast<int>(std::lround(value)), 0, 3);
            if (id == kParamReverb)
                reverb_.store(step);
            else if (id == kParamChorus)
                chorus_.store(step);
            else
                spatial_.store(step);
            return true;
        }
        return false;
    }

    double paramValue(clap_id id) const
    {
        if (id == kParamGain)
            return static_cast<double>(gain_.load());
        if (id == kParamReverb)
            return static_cast<double>(reverb_.load());
        if (id == kParamChorus)
            return static_cast<double>(chorus_.load());
        if (id == kParamSpatial)
            return static_cast<double>(spatial_.load());
        return 0.0;
    }

    struct PendingEvent {
        std::uint32_t time = 0;
        std::uint32_t midi = 0;
        clap_id paramId = 0;
        double paramValue = 0.0;
        bool isParam = false;
        bool isSysEx = false;
    };

    static void pushMidi(std::vector<PendingEvent>& events, std::uint32_t time,
                         std::uint32_t dword)
    {
        PendingEvent event;
        event.time = time;
        event.midi = dword;
        events.push_back(std::move(event));
    }

    static void pushSysEx(std::vector<PendingEvent>& events, std::uint32_t time)
    {
        PendingEvent event;
        event.time = time;
        event.isSysEx = true;
        events.push_back(std::move(event));
    }

    static void pushParam(std::vector<PendingEvent>& events, std::uint32_t time,
                          clap_id id, double value)
    {
        PendingEvent event;
        event.time = time;
        event.paramId = id;
        event.paramValue = value;
        event.isParam = true;
        events.push_back(std::move(event));
    }

    std::vector<PendingEvent> collectEvents(const clap_process_t* process) const
    {
        std::vector<PendingEvent> events;
        if (!process || !process->in_events || !process->in_events->size
            || !process->in_events->get)
            return events;
        const std::uint32_t count = process->in_events->size(process->in_events);
        const std::uint32_t frames = process->frames_count;
        events.reserve(std::min<std::uint32_t>(count, 4096));
        for (std::uint32_t i = 0; i < count; ++i) {
            const clap_event_header_t* hdr =
                process->in_events->get(process->in_events, i);
            if (!hdr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID)
                continue;
            const std::uint32_t time = std::min(hdr->time, frames);
            switch (hdr->type) {
            case CLAP_EVENT_NOTE_ON:
            case CLAP_EVENT_NOTE_OFF:
            case CLAP_EVENT_NOTE_CHOKE: {
                if (hdr->size < sizeof(clap_event_note_t))
                    break;
                const auto* note = reinterpret_cast<const clap_event_note_t*>(hdr);
                const int channel = clampChannel(note->channel);
                const int key = clampKey(note->key);
                if (channel < 0 || key < 0)
                    break;
                if (hdr->type == CLAP_EVENT_NOTE_ON) {
                    const int velocity = clampVelocity(note->velocity);
                    pushMidi(events, time,
                             0x90u | std::uint32_t(channel)
                                 | (std::uint32_t(key) << 8)
                                 | (std::uint32_t(velocity) << 16));
                } else {
                    pushMidi(events, time,
                             0x80u | std::uint32_t(channel)
                                 | (std::uint32_t(key) << 8));
                }
                break;
            }
            case CLAP_EVENT_MIDI: {
                if (hdr->size < sizeof(clap_event_midi_t))
                    break;
                const auto* midi = reinterpret_cast<const clap_event_midi_t*>(hdr);
                const int length = midiLength(midi->data[0]);
                if (length == 0)
                    break;
                const std::uint32_t dword = std::uint32_t(midi->data[0])
                    | (std::uint32_t(midi->data[1]) << 8)
                    | (std::uint32_t(length >= 3 ? midi->data[2] : 0) << 16);
                pushMidi(events, time, dword);
                break;
            }
            case CLAP_EVENT_MIDI_SYSEX: {
                if (hdr->size < sizeof(clap_event_midi_sysex_t))
                    break;
                const auto* sysex = reinterpret_cast<const clap_event_midi_sysex_t*>(hdr);
                if (isGmReset(sysex->buffer, sysex->size))
                    pushSysEx(events, time);
                break;
            }
            case CLAP_EVENT_PARAM_VALUE: {
                if (hdr->size < sizeof(clap_event_param_value_t))
                    break;
                const auto* param = reinterpret_cast<const clap_event_param_value_t*>(hdr);
                pushParam(events, time, param->param_id, param->value);
                break;
            }
            default:
                break;
            }
        }
        std::stable_sort(events.begin(), events.end(),
                         [](const PendingEvent& a, const PendingEvent& b) {
                             return a.time < b.time;
                         });
        return events;
    }

    void sendPendingLocked(const PendingEvent& event)
    {
        if (!synth_)
            return;
        if (event.isParam) {
            if (setParamById(event.paramId, event.paramValue))
                applyEffectsLocked();
        } else if (event.isSysEx) {
            resetGmLocked();
        } else {
            synth_->sendMidi(event.midi);
        }
    }

    clap_process_status process(const clap_process_t* process)
    {
        if (!process || !synth_)
            return CLAP_PROCESS_ERROR;
        if (process->audio_outputs_count < 1 || !process->audio_outputs)
            return CLAP_PROCESS_ERROR;
        clap_audio_buffer_t& output = process->audio_outputs[0];
        if (output.channel_count < 1 || !output.data32 || !output.data32[0])
            return CLAP_PROCESS_ERROR;

        const std::uint32_t frames = process->frames_count;
        float* left = output.data32[0];
        float* right = output.channel_count > 1 ? output.data32[1] : nullptr;
        output.constant_mask = 0;
        if (frames == 0)
            return CLAP_PROCESS_CONTINUE;
        std::fill_n(left, frames, 0.0f);
        if (right)
            std::fill_n(right, frames, 0.0f);

        std::lock_guard<std::mutex> lock(mutex_);
        if (!synth_)
            return CLAP_PROCESS_ERROR;
        applyEffectsLocked();
        const std::vector<PendingEvent> events = collectEvents(process);

        std::uint32_t offset = 0;
        std::size_t eventIndex = 0;
        while (offset < frames) {
            while (eventIndex < events.size() && events[eventIndex].time <= offset) {
                sendPendingLocked(events[eventIndex]);
                ++eventIndex;
            }
            std::uint32_t next = frames;
            if (eventIndex < events.size())
                next = std::min(frames, events[eventIndex].time);
            if (next > offset) {
                applyEffectsLocked();
                renderSegment(left + offset, right ? right + offset : nullptr,
                              next - offset, gain_.load());
                offset = next;
            } else if (eventIndex < events.size()) {
                sendPendingLocked(events[eventIndex]);
                ++eventIndex;
            } else {
                applyEffectsLocked();
                renderSegment(left + offset, right ? right + offset : nullptr,
                              frames - offset, gain_.load());
                offset = frames;
            }
        }
        while (eventIndex < events.size()) {
            sendPendingLocked(events[eventIndex]);
            ++eventIndex;
        }
        return CLAP_PROCESS_CONTINUE;
    }

    // Audio ports extension
    static std::uint32_t CLAP_ABI audioPortCount(const clap_plugin_t*,
                                                 bool isInput)
    {
        return isInput ? 0u : 1u;
    }

    static bool CLAP_ABI audioPortGet(const clap_plugin_t*, std::uint32_t index,
                                      bool isInput,
                                      clap_audio_port_info_t* info)
    {
        if (!info || isInput || index != 0)
            return false;
        std::memset(info, 0, sizeof(*info));
        info->id = 0;
        std::snprintf(info->name, sizeof(info->name), "%s", "Output");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }

    // Note ports extension
    static std::uint32_t CLAP_ABI notePortCount(const clap_plugin_t*,
                                                bool isInput)
    {
        return isInput ? 1u : 0u;
    }

    static bool CLAP_ABI notePortGet(const clap_plugin_t*, std::uint32_t index,
                                     bool isInput,
                                     clap_note_port_info_t* info)
    {
        if (!info || !isInput || index != 0)
            return false;
        std::memset(info, 0, sizeof(*info));
        info->id = 0;
        info->supported_dialects =
            CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
        info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::snprintf(info->name, sizeof(info->name), "%s", "Notes");
        return true;
    }

    // Parameters extension
    static std::uint32_t CLAP_ABI paramCount(const clap_plugin_t*)
    {
        return kNumParams;
    }

    static clap_id paramIdForIndex(std::uint32_t index)
    {
        switch (index) {
        case 0:
            return kParamReverb;
        case 1:
            return kParamChorus;
        case 2:
            return kParamSpatial;
        case 3:
            return kParamGain;
        default:
            return CLAP_INVALID_ID;
        }
    }

    static bool CLAP_ABI paramGetInfo(const clap_plugin_t* plugin,
                                      std::uint32_t index,
                                      clap_param_info_t* info)
    {
        Plugin* self = from(plugin);
        if (!self || !info || index >= kNumParams)
            return false;
        std::memset(info, 0, sizeof(*info));
        info->id = paramIdForIndex(index);
        info->cookie = nullptr;
        switch (index) {
        case 0:
            info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_ENUM
                | CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            std::snprintf(info->name, sizeof(info->name), "%s", "Reverb");
            info->min_value = 0.0;
            info->max_value = 3.0;
            info->default_value = self->defaultReverb_;
            break;
        case 1:
            info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_ENUM
                | CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            std::snprintf(info->name, sizeof(info->name), "%s", "Chorus");
            info->min_value = 0.0;
            info->max_value = 3.0;
            info->default_value = self->defaultChorus_;
            break;
        case 2:
            info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_ENUM
                | CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            std::snprintf(info->name, sizeof(info->name), "%s", "Spatial");
            info->min_value = 0.0;
            info->max_value = 3.0;
            info->default_value = self->defaultSpatial_;
            break;
        default:
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            std::snprintf(info->name, sizeof(info->name), "%s", "Gain");
            info->min_value = 0.0;
            info->max_value = 1.0;
            info->default_value = self->defaultGain_;
            break;
        }
        std::snprintf(info->module, sizeof(info->module), "%s", "Effects");
        return true;
    }

    static bool CLAP_ABI paramGetValue(const clap_plugin_t* plugin, clap_id id,
                                       double* outValue)
    {
        Plugin* self = from(plugin);
        if (!self || !outValue)
            return false;
        if (id != kParamReverb && id != kParamChorus && id != kParamSpatial
            && id != kParamGain)
            return false;
        *outValue = self->paramValue(id);
        return true;
    }

    static bool CLAP_ABI paramValueToText(const clap_plugin_t* plugin,
                                          clap_id id, double value,
                                          char* outBuffer,
                                          std::uint32_t capacity)
    {
        Plugin* self = from(plugin);
        if (!self || !outBuffer || capacity == 0)
            return false;
        if (id == kParamGain) {
            std::snprintf(outBuffer, capacity, "%.0f%%",
                          std::clamp(value, 0.0, 1.0) * 100.0);
            return true;
        }
        if (id != kParamReverb && id != kParamChorus && id != kParamSpatial)
            return false;
        const int step = std::clamp(static_cast<int>(std::lround(value)), 0, 3);
        std::snprintf(outBuffer, capacity, "%d", step);
        return true;
    }

    static bool CLAP_ABI paramTextToValue(const clap_plugin_t* plugin,
                                          clap_id id, const char* text,
                                          double* outValue)
    {
        Plugin* self = from(plugin);
        if (!self || !text || !outValue)
            return false;
        while (*text && std::isspace(static_cast<unsigned char>(*text)))
            ++text;
        if (!*text)
            return false;
        errno = 0;
        char* end = nullptr;
        const double parsed = std::strtod(text, &end);
        if (end == text || !std::isfinite(parsed))
            return false;
        while (*end && std::isspace(static_cast<unsigned char>(*end)))
            ++end;
        bool percent = false;
        if (*end == '%') {
            percent = true;
            ++end;
            while (*end && std::isspace(static_cast<unsigned char>(*end)))
                ++end;
        }
        if (*end != '\0')
            return false;
        if (id == kParamGain) {
            double value = parsed;
            if (percent || value > 1.0)
                value /= 100.0;
            *outValue = std::clamp(value, 0.0, 1.0);
            return true;
        }
        if (id != kParamReverb && id != kParamChorus && id != kParamSpatial)
            return false;
        *outValue = static_cast<double>(std::clamp(
            static_cast<int>(std::lround(parsed)), 0, 3));
        return true;
    }

    static void CLAP_ABI paramFlush(const clap_plugin_t* plugin,
                                    const clap_input_events_t* in,
                                    const clap_output_events_t*)
    {
        Plugin* self = from(plugin);
        if (!self || !in || !in->size || !in->get)
            return;
        try {
            std::lock_guard<std::mutex> lock(self->mutex_);
            if (!self->synth_)
                return;
            const std::uint32_t count = in->size(in);
            for (std::uint32_t i = 0; i < count; ++i) {
                const clap_event_header_t* hdr = in->get(in, i);
                if (!hdr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID
                    || hdr->type != CLAP_EVENT_PARAM_VALUE
                    || hdr->size < sizeof(clap_event_param_value_t))
                    continue;
                const auto* param =
                    reinterpret_cast<const clap_event_param_value_t*>(hdr);
                if (self->setParamById(param->param_id, param->value))
                    self->applyEffectsLocked();
            }
        } catch (...) {
        }
    }

    // State extension
    static bool streamWrite(const clap_ostream_t* stream, const void* data,
                            std::uint64_t size)
    {
        if (!stream || !stream->write)
            return false;
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        std::uint64_t offset = 0;
        while (offset < size) {
            const std::int64_t written =
                stream->write(stream, bytes + offset, size - offset);
            if (written <= 0)
                return false;
            offset += static_cast<std::uint64_t>(written);
        }
        return true;
    }

    static bool streamReadExact(const clap_istream_t* stream, void* data,
                                std::uint64_t size)
    {
        if (!stream || !stream->read)
            return false;
        auto* bytes = static_cast<std::uint8_t*>(data);
        std::uint64_t offset = 0;
        while (offset < size) {
            const std::int64_t got = stream->read(stream, bytes + offset,
                                                  size - offset);
            if (got <= 0)
                return false;
            offset += static_cast<std::uint64_t>(got);
        }
        return true;
    }

    static bool CLAP_ABI stateSave(const clap_plugin_t* plugin,
                                   const clap_ostream_t* stream)
    {
        Plugin* self = from(plugin);
        if (!self || !stream)
            return false;
        try {
            std::vector<std::uint8_t> state;
            state.insert(state.end(), std::begin(kChunkMagic), std::end(kChunkMagic));
            append(state, kChunkVersion);
            append(state, static_cast<std::uint32_t>(self->reverb_.load()));
            append(state, static_cast<std::uint32_t>(self->chorus_.load()));
            append(state, static_cast<std::uint32_t>(self->spatial_.load()));
            append(state, self->gain_.load());
            return streamWrite(stream, state.data(), state.size());
        } catch (...) {
            return false;
        }
    }

    static bool CLAP_ABI stateLoad(const clap_plugin_t* plugin,
                                   const clap_istream_t* stream)
    {
        Plugin* self = from(plugin);
        if (!self || !stream)
            return false;
        constexpr std::size_t headerSize = sizeof(kChunkMagic)
            + sizeof(std::uint32_t) + 3 * sizeof(std::uint32_t) + sizeof(float);
        try {
            std::uint8_t bytes[headerSize] {};
            if (!streamReadExact(stream, bytes, sizeof(bytes)))
                return false;
            if (std::memcmp(bytes, kChunkMagic, sizeof(kChunkMagic)) != 0)
                return false;
            std::size_t offset = sizeof(kChunkMagic);
            std::uint32_t version = 0;
            std::uint32_t reverb = 0;
            std::uint32_t chorus = 0;
            std::uint32_t spatial = 0;
            float gain = 1.0f;
            std::memcpy(&version, bytes + offset, sizeof(version));
            offset += sizeof(version);
            if (version != kChunkVersion)
                return false;
            std::memcpy(&reverb, bytes + offset, sizeof(reverb));
            offset += sizeof(reverb);
            std::memcpy(&chorus, bytes + offset, sizeof(chorus));
            offset += sizeof(chorus);
            std::memcpy(&spatial, bytes + offset, sizeof(spatial));
            offset += sizeof(spatial);
            std::memcpy(&gain, bytes + offset, sizeof(gain));
            if (!std::isfinite(gain))
                return false;
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->reverb_.store(static_cast<int>(std::min<std::uint32_t>(reverb, 3)));
            self->chorus_.store(static_cast<int>(std::min<std::uint32_t>(chorus, 3)));
            self->spatial_.store(static_cast<int>(std::min<std::uint32_t>(spatial, 3)));
            self->gain_.store(std::clamp(gain, 0.0f, 1.0f));
            self->applyEffectsLocked();
            return true;
        } catch (...) {
            return false;
        }
    }

    template <typename T>
    static void append(std::vector<std::uint8_t>& out, const T& value)
    {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        out.insert(out.end(), bytes, bytes + sizeof(value));
    }

    // Tail extension
    static std::uint32_t CLAP_ABI tailGet(const clap_plugin_t* plugin)
    {
        Plugin* self = from(plugin);
        if (!self)
            return 0;
        std::lock_guard<std::mutex> lock(self->mutex_);
        const double samples = self->hostRate_ * 2.0;
        if (!std::isfinite(samples) || samples <= 0.0)
            return 0;
        return static_cast<std::uint32_t>(
            std::min(samples, static_cast<double>(
                                  std::numeric_limits<std::uint32_t>::max())));
    }

    static constexpr const char* kFeatures[] = {
        CLAP_PLUGIN_FEATURE_INSTRUMENT,
        CLAP_PLUGIN_FEATURE_SYNTHESIZER,
        CLAP_PLUGIN_FEATURE_STEREO,
        nullptr,
    };

    static constexpr clap_plugin_descriptor_t kPluginDescriptor = {
        CLAP_VERSION,
        kPluginId,
        kPluginName,
        kVendorName,
        kPluginUrl,
        "",
        "",
        kPluginVersion,
        kProductName,
        kFeatures,
    };

    static constexpr clap_plugin_audio_ports_t kAudioPorts = {
        &Plugin::audioPortCount,
        &Plugin::audioPortGet,
    };

    static constexpr clap_plugin_note_ports_t kNotePorts = {
        &Plugin::notePortCount,
        &Plugin::notePortGet,
    };

    static constexpr clap_plugin_params_t kParams = {
        &Plugin::paramCount,
        &Plugin::paramGetInfo,
        &Plugin::paramGetValue,
        &Plugin::paramValueToText,
        &Plugin::paramTextToValue,
        &Plugin::paramFlush,
    };

    static constexpr clap_plugin_state_t kState = {
        &Plugin::stateSave,
        &Plugin::stateLoad,
    };

    static constexpr clap_plugin_tail_t kTail = {
        &Plugin::tailGet,
    };

    clap_plugin_t plugin_ {};
    const clap_host_t* host_ = nullptr;
    std::filesystem::path pluginDirectory_;
    std::unique_ptr<ClapSynth> synth_;
    std::mutex mutex_;

    std::atomic<int> reverb_ { 1 };
    std::atomic<int> chorus_ { 1 };
    std::atomic<int> spatial_ { 0 };
    std::atomic<float> gain_ { 1.0f };
    int defaultReverb_ = 1;
    int defaultChorus_ = 1;
    int defaultSpatial_ = 0;
    float defaultGain_ = 1.0f;
    std::uint32_t appliedFlags_ = 0xFFFFFFFFu;

    double hostRate_ = 44100.0;
    double ratio_ = static_cast<double>(kNativeRate) / 44100.0;
    std::int16_t nativeBlock_[kNativeFrames * 2] {};
    int nativePos_ = kNativeFrames;
    std::int16_t prevLeft_ = 0;
    std::int16_t prevRight_ = 0;
    std::int16_t currLeft_ = 0;
    std::int16_t currRight_ = 0;
    double phase_ = 0.0;
    bool primed_ = false;
};

namespace {

std::mutex gEntryMutex;
int gEntryInitCount = 0;
std::filesystem::path gPluginDirectory;

bool CLAP_ABI clapInit(const char* pluginPath)
{
    std::lock_guard<std::mutex> lock(gEntryMutex);
    if (gEntryInitCount > 0) {
        ++gEntryInitCount;
        return true;
    }
    try {
        gPluginDirectory = normalizePluginDirectory(
            pluginPath ? ecwcli::stringToPath(pluginPath) : std::filesystem::path {});
        ++gEntryInitCount;
        return true;
    } catch (...) {
        gPluginDirectory.clear();
        gEntryInitCount = 0;
        return false;
    }
}

void CLAP_ABI clapDeinit()
{
    std::lock_guard<std::mutex> lock(gEntryMutex);
    if (gEntryInitCount > 0)
        --gEntryInitCount;
    if (gEntryInitCount == 0)
        gPluginDirectory.clear();
}

std::filesystem::path pluginDirectoryForFactory()
{
    std::lock_guard<std::mutex> lock(gEntryMutex);
    return gPluginDirectory;
}

std::uint32_t CLAP_ABI factoryGetPluginCount(const clap_plugin_factory_t*)
{
    return 1;
}

const clap_plugin_descriptor_t* CLAP_ABI factoryGetPluginDescriptor(
    const clap_plugin_factory_t*, std::uint32_t index)
{
    return index == 0 ? Plugin::descriptor() : nullptr;
}

const clap_plugin_t* CLAP_ABI factoryCreatePlugin(
    const clap_plugin_factory_t*, const clap_host_t* host,
    const char* pluginId)
{
    if (!host || !pluginId || std::strcmp(pluginId, kPluginId) != 0)
        return nullptr;
    try {
        auto plugin = std::make_unique<Plugin>(host, pluginDirectoryForFactory());
        const clap_plugin_t* result = plugin->clapPlugin();
        plugin.release();
        return result;
    } catch (...) {
        return nullptr;
    }
}

constexpr clap_plugin_factory_t kFactory = {
    &factoryGetPluginCount,
    &factoryGetPluginDescriptor,
    &factoryCreatePlugin,
};

const void* CLAP_ABI clapGetFactory(const char* factoryId)
{
    if (factoryId && std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0)
        return &kFactory;
    return nullptr;
}

} // namespace
} // namespace ecwclap

extern "C" {
CLAP_EXPORT extern const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION,
    &ecwclap::clapInit,
    &ecwclap::clapDeinit,
    &ecwclap::clapGetFactory,
};
}
