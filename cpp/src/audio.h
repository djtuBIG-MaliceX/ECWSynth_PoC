#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ecwcli {

struct AudioDevice {
    int index = 0;
    std::string id;
    std::string name;
    int defaultRate = 0;
    bool isDefault = false;
};

std::vector<AudioDevice> listAudioDevices();
bool selectAudioDevice(const std::string& spec, AudioDevice& out,
                       std::string& error);

class AudioStream {
public:
    virtual ~AudioStream() = default;
    virtual void write(const std::int16_t* interleavedSamples,
                       std::size_t sampleCount) = 0;
    // Discard queued audio and restart output after a pacing stall so
    // accumulated backlog does not raise latency permanently.
    virtual void resync() {}
    // Human-readable negotiated device timing for startup diagnostics;
    // empty when the backend does not report one.
    virtual std::string timingInfo() const { return {}; }
    virtual void close() = 0;
};

std::unique_ptr<AudioStream> openAudioStream(
    const AudioDevice& device, std::optional<int> requestedRate,
    int& actualRate, std::string& error, int prebufferMs = 30);

// Mirrors the Python LinearResampler used for non-22050 Hz device rates.
class LinearResampler {
public:
    LinearResampler(int srcRate, int dstRate);
    std::vector<std::int16_t> process(const std::int16_t* interleaved,
                                      std::size_t frameCount);

private:
    double ratio_ = 1.0;
    double t_ = 0.0;
};

} // namespace ecwcli
