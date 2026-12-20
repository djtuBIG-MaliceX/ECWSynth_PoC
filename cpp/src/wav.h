#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace ecwcli {

class WavWriter {
public:
    WavWriter(const std::filesystem::path& path, int sampleRate = 22050,
              int channels = 2);
    ~WavWriter();

    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    void write(const std::int16_t* interleavedSamples, std::size_t sampleCount);
    void close();

    std::size_t frames() const { return frames_; }
    int peak() const { return peak_; }
    const std::filesystem::path& path() const { return path_; }

private:
    void writeHeader(std::uint32_t dataBytes);

    std::filesystem::path path_;
    std::fstream file_;
    int sampleRate_ = 22050;
    int channels_ = 2;
    std::size_t frames_ = 0;
    int peak_ = 0;
    bool open_ = false;
};

std::filesystem::path nextOutputWavPath();

class WavLogController {
public:
    void start(const std::filesystem::path& path);
    void stop();
    void toggle();
    void write(const std::int16_t* interleavedSamples, std::size_t sampleCount);

    bool active() const { return recorder_ != nullptr; }

private:
    std::unique_ptr<WavWriter> recorder_;
    std::filesystem::path path_;
};

} // namespace ecwcli
