#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace ecw {

enum class DriverKind {
    vxd,
    wdm,
};

// Native execution of the Creative ECW software synthesizer.
// DriverKind::vxd runs the compile-time CTAUD9X.VXD reconstruction (no driver
// image is loaded); DriverKind::wdm maps and executes CTAUD2K.SYS at runtime.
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
