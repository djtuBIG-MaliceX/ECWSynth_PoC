#pragma once

#include "synth_backend.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace ecwcli {

constexpr int kSampleRate = 22050;
constexpr int kChannels = 2;
constexpr int kFramesPerBlock = 256;
constexpr int kSamplesPerBlock = kFramesPerBlock * kChannels;
constexpr int kBlockBytes = kSamplesPerBlock * sizeof(std::int16_t);

struct EffectsState {
    int reverb = 0;
    int chorus = 0;
    int spatial = 0;
    std::uint32_t flags = 0;
};

class SynthHost {
public:
    SynthHost(DriverKind kind, EngineMode mode,
              const std::filesystem::path& driverPath,
              const std::filesystem::path& ecwPath);

    void sendMidi(std::uint32_t dword);
    void renderBlock(std::int16_t* outFrames);
    void sendMidiEventInt(std::uint32_t dword);
    bool sendMidiEventBytes(const std::vector<std::uint8_t>& bytes);

    // Translates GM System On/Off SysEx into driver short messages.
    void resetGm();
    // Returns true when the message was translated; throws on malformed SysEx.
    bool sendSysex(const std::vector<std::uint8_t>& data);

    void setRendererFlags(std::uint32_t flags);
    std::uint32_t rendererFlags();
    std::uint32_t setEffects(int reverb, int chorus, int spatial);
    EffectsState getEffects();

    std::string engineDescription() const;
    void close();

private:
    std::unique_ptr<SynthBackend> backend_;
};

} // namespace ecwcli
