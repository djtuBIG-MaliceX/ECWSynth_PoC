#include "synth_host.h"

#include <stdexcept>

namespace ecwcli {

SynthHost::SynthHost(DriverKind kind, EngineMode mode,
                     const std::filesystem::path& driverPath,
                     const std::filesystem::path& ecwPath)
    : backend_(createSynthBackend(kind, mode, driverPath, ecwPath))
{
}

void SynthHost::sendMidi(std::uint32_t dword)
{
    backend_->sendMidi(dword);
}

void SynthHost::renderBlock(std::int16_t* outFrames)
{
    backend_->renderBlock(outFrames);
}

void SynthHost::sendMidiEventInt(std::uint32_t dword)
{
    sendMidi(dword);
}

bool SynthHost::sendMidiEventBytes(const std::vector<std::uint8_t>& bytes)
{
    return sendSysex(bytes);
}

void SynthHost::resetGm()
{
    for (int ch = 0; ch < 16; ++ch) {
        const std::uint32_t statusCc = 0xB0u | static_cast<std::uint32_t>(ch);
        const int ccs[][2] = {
            {120, 0}, {123, 0}, {121, 0}, {64, 0}, {66, 0}, {67, 0},
            {65, 0},  {1, 0},   {2, 0},   {5, 0},  {68, 0}, {69, 0},
            {7, 100}, {10, 64}, {11, 127}, {0, 0}, {32, 0},
        };
        for (const auto& cc : ccs) {
            sendMidi(statusCc | (static_cast<std::uint32_t>(cc[0]) << 8)
                     | (static_cast<std::uint32_t>(cc[1]) << 16));
        }
        sendMidi(0xE0u | static_cast<std::uint32_t>(ch) | (0x40u << 16));
        sendMidi(0xC0u | static_cast<std::uint32_t>(ch));
        const int rpn[][2] = {
            {101, 0}, {100, 0}, {6, 2}, {38, 0}, {101, 127}, {100, 127},
        };
        for (const auto& cc : rpn) {
            sendMidi(statusCc | (static_cast<std::uint32_t>(cc[0]) << 8)
                     | (static_cast<std::uint32_t>(cc[1]) << 16));
        }
    }
}

bool SynthHost::sendSysex(const std::vector<std::uint8_t>& data)
{
    if (data.size() < 2 || data.front() != 0xF0 || data.back() != 0xF7)
        throw std::invalid_argument("SysEx message must start with F0 and end with F7");
    if (data.size() == 6 && data[1] == 0x7E && data[2] < 0x80
        && data[3] == 0x09
        && (data[4] == 0x01 || data[4] == 0x02 || data[4] == 0x03)) {
        resetGm();
        return true;
    }
    return false;
}

void SynthHost::setRendererFlags(std::uint32_t flags)
{
    backend_->setEffectsFlags(flags);
}

std::uint32_t SynthHost::rendererFlags()
{
    return backend_->effectsFlags();
}

std::uint32_t SynthHost::setEffects(int reverb, int chorus, int spatial)
{
    if (reverb < 0 || reverb > 3 || chorus < 0 || chorus > 3
        || spatial < 0 || spatial > 3) {
        throw std::invalid_argument("effect values must be integers 0..3");
    }
    const std::uint32_t flags = ((static_cast<std::uint32_t>(reverb) & 3u) << 16)
        | ((static_cast<std::uint32_t>(chorus) & 3u) << 8)
        | (static_cast<std::uint32_t>(spatial) & 3u);
    setRendererFlags(flags);
    return flags;
}

EffectsState SynthHost::getEffects()
{
    const std::uint32_t flags = rendererFlags();
    EffectsState state;
    state.flags = flags;
    state.reverb = static_cast<int>((flags >> 16) & 3u);
    state.chorus = static_cast<int>((flags >> 8) & 3u);
    state.spatial = static_cast<int>(flags & 3u);
    return state;
}

std::string SynthHost::engineDescription() const
{
    return backend_->engineDescription();
}

void SynthHost::close()
{
    if (backend_)
        backend_->close();
}

} // namespace ecwcli
