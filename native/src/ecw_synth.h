#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace ecw {

enum class DriverKind {
    vxd,
    wdm,
};

enum class EngineMode {
    automatic,  // vxd -> compiled reconstruction; wdm -> mapped driver image
    native,     // map/execute the driver image (CTAUD9X.VXD or CTAUD2K.SYS)
    decompiled, // compiled CTAUD9X.VXD reconstruction (VxD only)
};

// Native execution of the Creative ECW software synthesizer.
// EngineMode::automatic uses the compiled CTAUD9X.VXD reconstruction for the
// VxD driver and maps CTAUD2K.SYS for WDM. EngineMode::native maps and executes
// the requested driver image; EngineMode::decompiled explicitly uses the
// compile-time VxD reconstruction without loading a driver image.
class Synth {
public:
    Synth(DriverKind kind, const std::filesystem::path& driverPath,
          const std::filesystem::path& ecwPath,
          EngineMode mode = EngineMode::automatic);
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
