#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace ecw {

// Compile-time port of the CTAUD9X.VXD software synth engine.
// Unlike Synth's mapped-driver path this class does not load or execute
// CTAUD9X.VXD at runtime; it only reads the selected ECW bank.
class CompiledVxdSynth {
public:
    explicit CompiledVxdSynth(const std::filesystem::path& ecwPath);
    ~CompiledVxdSynth();

    CompiledVxdSynth(const CompiledVxdSynth&) = delete;
    CompiledVxdSynth& operator=(const CompiledVxdSynth&) = delete;

    void sendMidi(std::uint32_t dword);
    // Writes 256 stereo int16 frames (1024 bytes) at 22,050 Hz.
    void renderBlock(std::int16_t* outFrames);
    void setEffectsFlags(std::uint32_t flags);
    std::uint32_t effectsFlags() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace ecw
