#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace ecw {

enum class DriverKind {
    vxd,
    wdm,
};

// Native 32-bit execution of the Creative ECW software synthesizer.
// One Synth instance owns the process-wide mapped driver image (base 0x10000);
// run one worker process per instance for isolation.
class Synth {
public:
    Synth(DriverKind kind, const std::filesystem::path& driverPath,
          const std::filesystem::path& ecwPath);
    ~Synth();

    Synth(const Synth&) = delete;
    Synth& operator=(const Synth&) = delete;

    void sendMidi(std::uint32_t dword);
    // Writes 256 stereo int16 frames (1024 bytes / 512 samples).
    void renderBlock(std::int16_t* outFrames);
    void setEffectsFlags(std::uint32_t flags);
    std::uint32_t effectsFlags() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace ecw
