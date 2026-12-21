#include "vst2_abi.h"

#include "config.h"
#include "platform.h"
#if defined(ECW_COMPILED_DIRECT)
#include "vxd_compiled.h"
#elif defined(_WIN64)
#include "synth_backend.h"
#include "vxd_compiled.h"
#else
#include "ecw_synth.h"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if !defined(_WIN32)
#error "The VST2 target is Windows-only in this first pass"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace ecwvst {
namespace {

constexpr const char* kPluginName = "ECWSynth";
constexpr const char* kVendorName = "ECWSynth";
constexpr const char* kProductName = "Creative ECW Wavetable Synth";
constexpr int kNativeRate = 22050;
constexpr int kNativeFrames = 256;
constexpr int kParamReverb = 0;
constexpr int kParamChorus = 1;
constexpr int kParamSpatial = 2;
constexpr int kParamGain = 3;
constexpr int kNumParams = 4;
constexpr std::uint8_t kChunkMagic[8] = { 'E', 'C', 'W', 'V', 'S', 'T', '2', '\0' };
constexpr std::uint32_t kChunkVersion = 1;

std::string toLower(std::string value)
{
    for (char& ch : value)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

const std::filesystem::path& dllDirectory()
{
    static const std::filesystem::path directory = ecwcli::libraryDirectory(
        reinterpret_cast<const void*>(&dllDirectory));
    return directory;
}

std::filesystem::path findDriverAsset(const char* fileName)
{
    const std::filesystem::path relative = std::filesystem::path("driver")
        / fileName;
    if (const auto found = ecwcli::findRelativeFile(relative, dllDirectory()))
        return *found;
    return relative;
}

#if defined(_WIN64) && !defined(ECW_COMPILED_DIRECT)
std::filesystem::path findVstWorker()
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
        if (const auto found = ecwcli::findRelativeFile(relative, dllDirectory()))
            return *found;
    }
    return {};
}
#endif

void copyText(void* destination, const char* text, std::size_t capacity)
{
    if (destination == nullptr || capacity == 0)
        return;
    std::snprintf(static_cast<char*>(destination), capacity, "%s",
                  text ? text : "");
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

struct PendingEvent {
    vint32 delta = 0;
    std::uint32_t dword = 0;
    std::vector<std::uint8_t> sysex;
    bool isSysex = false;
    std::uint32_t sequence = 0;
};

#if defined(ECW_COMPILED_DIRECT)
class VstSynth {
public:
    VstSynth(bool, bool,
             const std::filesystem::path&,
             const std::filesystem::path& ecwPath)
        : compiled_(std::make_unique<ecw::CompiledVxdSynth>(ecwPath))
    {
    }

    void sendMidi(std::uint32_t dword) { compiled_->sendMidi(dword); }

    void renderBlock(std::int16_t* outFrames)
    {
        compiled_->renderBlock(outFrames);
    }

    void setEffectsFlags(std::uint32_t flags)
    {
        compiled_->setEffectsFlags(flags);
    }

    std::uint32_t effectsFlags() const
    {
        return compiled_->effectsFlags();
    }

private:
    std::unique_ptr<ecw::CompiledVxdSynth> compiled_;
};
#elif defined(_WIN64)
class VstSynth {
public:
    VstSynth(bool wdm, bool mappedVxd,
             const std::filesystem::path& driverPath,
             const std::filesystem::path& ecwPath)
    {
        if (wdm || mappedVxd) {
            worker_ = ecwcli::createSynthBackend(
                wdm ? ecwcli::DriverKind::wdm : ecwcli::DriverKind::vxd,
                ecwcli::EngineMode::native, driverPath, ecwPath,
                findVstWorker());
        } else {
            compiled_ = std::make_unique<ecw::CompiledVxdSynth>(ecwPath);
        }
    }

    ~VstSynth()
    {
        if (worker_)
            worker_->close();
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
class VstSynth {
public:
    VstSynth(bool wdm, bool mappedVxd,
             const std::filesystem::path& driverPath,
             const std::filesystem::path& ecwPath)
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
#endif

} // namespace

class Plugin {
public:
    explicit Plugin(HostCallback host)
        : host_(host)
    {
        std::memset(&effect_, 0, sizeof(effect_));
        effect_.magic = kEffectMagic;
        effect_.dispatcher = dispatchThunk;
        effect_.process = processAccumulateThunk;
        effect_.processReplacing = processReplacingThunk;
        effect_.setParameter = setParameterThunk;
        effect_.getParameter = getParameterThunk;
        effect_.numPrograms = 1;
        effect_.numParams = kNumParams;
        effect_.numInputs = 0;
        effect_.numOutputs = 2;
        effect_.flags = kFlagCanReplacing | kFlagProgramChunks | kFlagIsSynth;
        effect_.object = this;
        effect_.uniqueID = kPluginUniqueId;
        effect_.version = 1000;
        effect_.initialDelay = 0;

        ecwcli::Config config;
        if (const auto configPath = ecwcli::findConfigFile(dllDirectory())) {
            std::string error;
            if (!ecwcli::loadConfig(*configPath, config, error)) {
                std::fprintf(stderr, "ECWSynth: config error in %s: %s\n",
                             ecwcli::pathToString(*configPath).c_str(),
                             error.c_str());
                config = ecwcli::Config {};
            }
        }

        // config.engine is accepted for CLI parity; the VST2 DLL always uses
        // the native engine, so engine=unicorn is a no-op here.
        if (config.reverb)
            reverb_.store(*config.reverb);
        if (config.chorus)
            chorus_.store(*config.chorus);
        if (config.spatial)
            spatial_.store(*config.spatial);
        if (config.gain)
            gain_.store(*config.gain);
        if (config.samplerate)
            hostRate_ = static_cast<double>(*config.samplerate);
        ratio_ = static_cast<double>(kNativeRate) / hostRate_;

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
        const auto ecwPath = resolveAsset(
            "ECWSYNTH_ECW", config.ecw, "DEFAULT.ECW");
        synth_ = std::make_unique<VstSynth>(
            wdm, mappedVxd, driverPath, ecwPath);
        applyEffectsLocked();
    }

    ~Plugin()
    {
        synth_.reset();
    }

    AEffect* interface() { return &effect_; }

private:
    static Plugin* self(AEffect* effect)
    {
        return effect ? static_cast<Plugin*>(effect->object) : nullptr;
    }

    static vintptr ECW_VST_CALL dispatchThunk(AEffect* effect, vint32 opcode,
                                               vint32 index, vintptr value,
                                               void* ptr, float opt)
    {
        try {
            Plugin* plugin = self(effect);
            return plugin ? plugin->dispatch(opcode, index, value, ptr, opt) : 0;
        } catch (...) {
            return 0;
        }
    }

    static void ECW_VST_CALL processReplacingThunk(
        AEffect* effect, float** inputs, float** outputs, vint32 frames)
    {
        Plugin* plugin = self(effect);
        if (!plugin)
            return;
        try {
            plugin->process(inputs, outputs, frames, true);
        } catch (...) {
            if (outputs && frames > 0) {
                if (outputs[0])
                    std::memset(outputs[0], 0, std::size_t(frames) * sizeof(float));
                if (outputs[1])
                    std::memset(outputs[1], 0, std::size_t(frames) * sizeof(float));
            }
        }
    }

    static void ECW_VST_CALL processAccumulateThunk(
        AEffect* effect, float** inputs, float** outputs, vint32 frames)
    {
        Plugin* plugin = self(effect);
        if (!plugin)
            return;
        try {
            plugin->process(inputs, outputs, frames, false);
        } catch (...) {
        }
    }

    static void ECW_VST_CALL setParameterThunk(AEffect* effect, vint32 index,
                                                float value)
    {
        Plugin* plugin = self(effect);
        if (plugin)
            plugin->setParameter(index, value);
    }

    static float ECW_VST_CALL getParameterThunk(AEffect* effect, vint32 index)
    {
        Plugin* plugin = self(effect);
        return plugin ? plugin->getParameter(index) : 0.0f;
    }

    void applyEffectsLocked()
    {
        const std::uint32_t flags = ((std::uint32_t(reverb_) & 3u) << 16)
            | ((std::uint32_t(chorus_) & 3u) << 8)
            | (std::uint32_t(spatial_) & 3u);
        if (flags != appliedFlags_) {
            synth_->setEffectsFlags(flags);
            appliedFlags_ = flags;
        }
    }

    void resetGmLocked()
    {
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

    void sendPendingLocked(const PendingEvent& event)
    {
        if (!event.isSysex) {
            synth_->sendMidi(event.dword);
            return;
        }
        const auto& data = event.sysex;
        if (data.size() == 6 && data[0] == 0xF0 && data[1] == 0x7E
            && data[2] < 0x80 && data[3] == 0x09
            && (data[4] == 0x01 || data[4] == 0x02 || data[4] == 0x03)
            && data[5] == 0xF7) {
            resetGmLocked();
        }
    }

    vintptr dispatch(vint32 opcode, vint32 index, vintptr value, void* ptr,
                     float opt)
    {
        switch (opcode) {
        case opOpen:
            if (host_)
                host_(&effect_, hostWantMidi, 0, 1, nullptr, 0.0f);
            return 1;
        case opClose:
            // VST2 lifetime is host-driven: VSTPluginMain transfers ownership
            // of the Plugin and the host deletes it via effClose.
            delete this;
            return 1;
        case opSetProgram:
        case opSetProgramName:
        case opSetBlockSize:
            return 1;
        case opGetProgram:
            return 0;
        case opGetProgramName:
        case opGetProgramNameIndexed:
            copyText(ptr, "Default", 24);
            return 1;
        case opGetParamName: {
            static const char* const names[kNumParams] = {
                "Reverb", "Chorus", "Spatial", "Gain"
            };
            if (index >= 0 && index < kNumParams) {
                copyText(ptr, names[index], 24);
                return 1;
            }
            return 0;
        }
        case opGetParamDisplay: {
            if (index < 0 || index >= kNumParams)
                return 0;
            char text[32] {};
            if (index == kParamGain)
                std::snprintf(text, sizeof(text), "%.0f", gain_.load() * 100.0f);
            else if (index == kParamReverb)
                std::snprintf(text, sizeof(text), "%d", reverb_.load());
            else if (index == kParamChorus)
                std::snprintf(text, sizeof(text), "%d", chorus_.load());
            else
                std::snprintf(text, sizeof(text), "%d", spatial_.load());
            copyText(ptr, text, 24);
            return 1;
        }
        case opGetParamLabel:
            if (index < 0 || index >= kNumParams)
                return 0;
            copyText(ptr, index == kParamGain ? "%" : "", 16);
            return 1;
        case opSetSampleRate:
            if (opt > 1000.0f) {
                std::lock_guard<std::mutex> lock(mutex_);
                hostRate_ = opt;
                ratio_ = static_cast<double>(kNativeRate) / hostRate_;
                primed_ = false;
                nativePos_ = kNativeFrames;
            }
            return 1;
        case opMainsChanged:
            if (value == 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_.clear();
            }
            return 1;
        case opStartProcess:
            return 1;
        case opStopProcess:
            return 1;
        case opProcessEvents:
            return queueEvents(static_cast<VstEvents*>(ptr));
        case opGetChunk:
            if (!ptr)
                return 0;
            return getChunk(static_cast<void**>(ptr));
        case opSetChunk:
            return setChunk(ptr, value);
        case opCanBeAutomated:
            return index >= 0 && index < kNumParams ? 1 : 0;
        case opStringToParameter:
            return stringToParameter(index, static_cast<const char*>(ptr));
        case opGetPlugCategory:
            return plugCategorySynth;
        case opGetEffectName:
            copyText(ptr, kPluginName, 64);
            return 1;
        case opGetVendorString:
            copyText(ptr, kVendorName, 64);
            return 1;
        case opGetProductString:
            copyText(ptr, kProductName, 64);
            return 1;
        case opGetVendorVersion:
            return 1000;
        case opCanDo:
            if (!ptr)
                return 0;
            if (!std::strcmp(static_cast<const char*>(ptr), "receiveVstEvents")
                || !std::strcmp(static_cast<const char*>(ptr), "receiveVstMidiEvent")
                || !std::strcmp(static_cast<const char*>(ptr), "receiveVstSysexEvent"))
                return 1;
            return 0;
        case opGetTailSize:
            return static_cast<vintptr>(hostRate_ * 2.0);
        case opGetVstVersion:
            return 2400;
        case opSetProcessPrecision:
            return value == 0 ? 1 : 0; // 32-bit float only
        case opGetMidiInputChannels:
            return 16;
        case opGetMidiOutputChannels:
            return 0;
        default:
            return 0;
        }
    }

    void setParameter(vint32 index, float value)
    {
        if (index < 0 || index >= kNumParams)
            return;
        if (!std::isfinite(value))
            value = 0.0f;
        value = std::clamp(value, 0.0f, 1.0f);
        if (index == kParamGain) {
            gain_.store(value);
            return;
        }
        const int step = std::clamp(static_cast<int>(std::lround(value * 3.0f)),
                                    0, 3);
        if (index == kParamReverb)
            reverb_.store(step);
        else if (index == kParamChorus)
            chorus_.store(step);
        else
            spatial_.store(step);
    }

    float getParameter(vint32 index) const
    {
        if (index == kParamGain)
            return gain_.load();
        if (index == kParamReverb)
            return static_cast<float>(reverb_.load()) / 3.0f;
        if (index == kParamChorus)
            return static_cast<float>(chorus_.load()) / 3.0f;
        if (index == kParamSpatial)
            return static_cast<float>(spatial_.load()) / 3.0f;
        return 0.0f;
    }

    vintptr stringToParameter(vint32 index, const char* text)
    {
        if (!text || index < 0 || index >= kNumParams)
            return 0;
        const float parsed = static_cast<float>(std::atof(text));
        if (index == kParamGain)
            setParameter(index, parsed / 100.0f);
        else
            setParameter(index, static_cast<float>(std::clamp(
                                   static_cast<int>(std::lround(parsed)), 0, 3))
                                   / 3.0f);
        return 1;
    }

    vintptr queueEvents(VstEvents* list)
    {
        if (!list || list->numEvents < 0 || list->numEvents > 65536)
            return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        for (vint32 i = 0; i < list->numEvents; ++i) {
            VstEvent* base = list->events[i];
            if (!base)
                continue;
            if (base->type == kMidiEventType
                && base->byteSize >= kMidiEventByteSize) {
                const auto* midi = reinterpret_cast<const VstMidiEvent*>(base);
                const int length = midiLength(midi->midiData[0]);
                if (length == 0)
                    continue;
                PendingEvent event;
                event.delta = std::max<vint32>(0, base->deltaFrames);
                event.isSysex = false;
                event.dword = static_cast<std::uint32_t>(midi->midiData[0])
                    | (static_cast<std::uint32_t>(midi->midiData[1]) << 8)
                    | (static_cast<std::uint32_t>(
                           length >= 3 ? midi->midiData[2] : 0) << 16);
                event.sequence = sequence_++;
                pending_.push_back(std::move(event));
            } else if (base->type == kSysexEventType
                       && base->byteSize >= kSysexEventByteSize) {
                const auto* sysex = reinterpret_cast<const VstSysexEvent*>(base);
                if (sysex->dump && sysex->dumpBytes > 0
                    && sysex->dumpBytes <= 1024 * 1024) {
                    PendingEvent event;
                    event.delta = std::max<vint32>(0, base->deltaFrames);
                    event.isSysex = true;
                    const auto* data = reinterpret_cast<const std::uint8_t*>(
                        sysex->dump);
                    event.sysex.assign(data, data + sysex->dumpBytes);
                    event.sequence = sequence_++;
                    pending_.push_back(std::move(event));
                }
            }
        }
        return 1;
    }

    vintptr getChunk(void** destination)
    {
        if (!destination)
            return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        chunk_.clear();
        chunk_.insert(chunk_.end(), std::begin(kChunkMagic), std::end(kChunkMagic));
        const std::uint32_t version = kChunkVersion;
        append(chunk_, version);
        const std::uint32_t reverb = static_cast<std::uint32_t>(reverb_.load());
        const std::uint32_t chorus = static_cast<std::uint32_t>(chorus_.load());
        const std::uint32_t spatial = static_cast<std::uint32_t>(spatial_.load());
        const float gain = gain_.load();
        append(chunk_, reverb);
        append(chunk_, chorus);
        append(chunk_, spatial);
        append(chunk_, gain);
        *destination = chunk_.data();
        return static_cast<vintptr>(chunk_.size());
    }

    vintptr setChunk(const void* source, vintptr size)
    {
        constexpr std::size_t headerSize = sizeof(kChunkMagic) + sizeof(std::uint32_t)
            + 3 * sizeof(std::uint32_t) + sizeof(float);
        if (!source || size < static_cast<vintptr>(headerSize))
            return 0;
        const auto* bytes = static_cast<const std::uint8_t*>(source);
        if (std::memcmp(bytes, kChunkMagic, sizeof(kChunkMagic)) != 0)
            return 0;
        std::size_t offset = sizeof(kChunkMagic);
        std::uint32_t version = 0;
        std::uint32_t reverb = 0;
        std::uint32_t chorus = 0;
        std::uint32_t spatial = 0;
        float gain = 1.0f;
        std::memcpy(&version, bytes + offset, sizeof(version));
        offset += sizeof(version);
        if (version != kChunkVersion)
            return 0;
        std::memcpy(&reverb, bytes + offset, sizeof(reverb));
        offset += sizeof(reverb);
        std::memcpy(&chorus, bytes + offset, sizeof(chorus));
        offset += sizeof(chorus);
        std::memcpy(&spatial, bytes + offset, sizeof(spatial));
        offset += sizeof(spatial);
        std::memcpy(&gain, bytes + offset, sizeof(gain));
        if (!std::isfinite(gain))
            return 0;
        reverb_.store(static_cast<int>(std::min<std::uint32_t>(reverb, 3)));
        chorus_.store(static_cast<int>(std::min<std::uint32_t>(chorus, 3)));
        spatial_.store(static_cast<int>(std::min<std::uint32_t>(spatial, 3)));
        gain_.store(std::clamp(gain, 0.0f, 1.0f));
        return 1;
    }

    template <typename T>
    static void append(std::vector<std::uint8_t>& out, const T& value)
    {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        out.insert(out.end(), bytes, bytes + sizeof(value));
    }

    bool nextNativeSample(std::int16_t& left, std::int16_t& right)
    {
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
        if (primed_)
            return;
        nextNativeSample(prevLeft_, prevRight_);
        nextNativeSample(currLeft_, currRight_);
        phase_ = 0.0;
        primed_ = true;
    }

    void renderSegment(float* left, float* right, vint32 count, float gain)
    {
        if (!left || count <= 0)
            return;
        ensurePrimed();
        for (vint32 i = 0; i < count; ++i) {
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

    void process(float**, float** outputs, vint32 frames, bool replacing)
    {
        if (!outputs || frames <= 0)
            return;
        float* left = outputs[0];
        float* right = outputs[1];
        if (!left) {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.clear();
            return;
        }
        if (replacing) {
            std::memset(left, 0, std::size_t(frames) * sizeof(float));
            if (right)
                std::memset(right, 0, std::size_t(frames) * sizeof(float));
        }
        std::lock_guard<std::mutex> lock(mutex_);
        applyEffectsLocked();
        const float gain = gain_.load();

        std::stable_sort(pending_.begin(), pending_.end(),
                         [](const PendingEvent& a, const PendingEvent& b) {
                             if (a.delta != b.delta)
                                 return a.delta < b.delta;
                             return a.sequence < b.sequence;
                         });

        vint32 offset = 0;
        std::size_t eventIndex = 0;
        while (offset < frames) {
            while (eventIndex < pending_.size()
                   && pending_[eventIndex].delta <= offset) {
                sendPendingLocked(pending_[eventIndex]);
                ++eventIndex;
            }
            vint32 next = frames;
            if (eventIndex < pending_.size()) {
                const vint32 delta = std::clamp(
                    pending_[eventIndex].delta, offset, frames);
                if (delta > offset)
                    next = delta;
            }
            if (next <= offset) {
                if (eventIndex < pending_.size()) {
                    sendPendingLocked(pending_[eventIndex]);
                    ++eventIndex;
                    continue;
                }
                next = offset + 1;
            }
            const vint32 count = next - offset;
            if (replacing) {
                std::vector<float> tempLeft(static_cast<std::size_t>(count));
                std::vector<float> tempRight(static_cast<std::size_t>(count));
                renderSegment(tempLeft.data(), tempRight.data(), count, gain);
                std::copy(tempLeft.begin(), tempLeft.end(), left + offset);
                if (right)
                    std::copy(tempRight.begin(), tempRight.end(), right + offset);
            } else {
                std::vector<float> tempLeft(static_cast<std::size_t>(count), 0.0f);
                std::vector<float> tempRight(static_cast<std::size_t>(count), 0.0f);
                renderSegment(tempLeft.data(), tempRight.data(), count, gain);
                for (vint32 i = 0; i < count; ++i) {
                    left[offset + i] += tempLeft[static_cast<std::size_t>(i)];
                    if (right)
                        right[offset + i] += tempRight[static_cast<std::size_t>(i)];
                }
            }
            offset = next;
        }

        // Events with delta >= frames belong to a later block.
        std::vector<PendingEvent> remaining;
        for (; eventIndex < pending_.size(); ++eventIndex) {
            PendingEvent event = std::move(pending_[eventIndex]);
            event.delta -= frames;
            if (event.delta < 0)
                event.delta = 0;
            remaining.push_back(std::move(event));
        }
        pending_ = std::move(remaining);
    }

    AEffect effect_ {};
    HostCallback host_ = nullptr;
    std::unique_ptr<VstSynth> synth_;
    std::mutex mutex_;
    std::vector<PendingEvent> pending_;
    std::uint32_t sequence_ = 0;
    std::vector<std::uint8_t> chunk_;

    std::atomic<int> reverb_ { 1 };
    std::atomic<int> chorus_ { 1 };
    std::atomic<int> spatial_ { 0 };
    std::atomic<float> gain_ { 1.0f };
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

} // namespace ecwvst

extern "C" __declspec(dllexport) ecwvst::AEffect* ECW_VST_CALL
VSTPluginMain(ecwvst::HostCallback host)
{
    if (!host)
        return nullptr;
    try {
        std::unique_ptr<ecwvst::Plugin> plugin =
            std::make_unique<ecwvst::Plugin>(host);
        ecwvst::AEffect* effect = plugin->interface();
        plugin.release(); // Ownership transfers to the VST host; effClose deletes.
        return effect;
    } catch (...) {
        return nullptr;
    }
}
