#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace ecwcli {

enum class DriverKind {
    vxd,
    wdm,
};

enum class EngineMode {
    automatic,
    native,
    decompiled,
};

// Low-level native engine interface. 32-bit Windows builds implement this by
// linking the Creative driver core directly; 64-bit builds (and POSIX builds)
// use the 32-bit ecwsynth-worker process because the original driver code is
// 32-bit x86.
class SynthBackend {
public:
    virtual ~SynthBackend() = default;

    virtual void sendMidi(std::uint32_t dword) = 0;
    // Writes 256 interleaved stereo int16 frames (512 samples).
    virtual void renderBlock(std::int16_t* outFrames) = 0;
    virtual void setEffectsFlags(std::uint32_t flags) = 0;
    virtual std::uint32_t effectsFlags() = 0;

    virtual std::string engineDescription() const = 0;
    virtual void close() = 0;
};

std::unique_ptr<SynthBackend> createSynthBackend(
    DriverKind kind, EngineMode mode, const std::filesystem::path& driverPath,
    const std::filesystem::path& ecwPath,
    const std::filesystem::path& workerPath = {});

// Engine label for host diagnostics before a backend is constructed; mirrors
// createSynthBackend()'s routing ("native direct", "native compiled", or
// "native worker").
const char* plannedEngineLabel(DriverKind kind, EngineMode mode);

} // namespace ecwcli
