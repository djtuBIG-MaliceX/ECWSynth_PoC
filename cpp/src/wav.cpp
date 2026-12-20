#include "wav.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace ecwcli {
namespace {

void putU16(std::fstream& file, std::uint16_t value)
{
    const char bytes[2] {
        static_cast<char>(value & 0xFF),
        static_cast<char>((value >> 8) & 0xFF),
    };
    file.write(bytes, 2);
}

void putU32(std::fstream& file, std::uint32_t value)
{
    const char bytes[4] {
        static_cast<char>(value & 0xFF),
        static_cast<char>((value >> 8) & 0xFF),
        static_cast<char>((value >> 16) & 0xFF),
        static_cast<char>((value >> 24) & 0xFF),
    };
    file.write(bytes, 4);
}

std::string currentDate()
{
    const std::time_t now = std::time(nullptr);
    std::tm local {};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[32] {};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d", &local);
    return buffer;
}

} // namespace

WavWriter::WavWriter(const std::filesystem::path& path, int sampleRate,
                     int channels)
    : path_(path)
    , sampleRate_(sampleRate)
    , channels_(channels)
{
    if (path_.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path_.parent_path(), ec);
    }
    file_.open(path_, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!file_)
        throw std::runtime_error("cannot open WAV file for writing: " + path_.string());
    writeHeader(0);
    open_ = true;
}

WavWriter::~WavWriter()
{
    try {
        close();
    } catch (...) {
    }
}

void WavWriter::writeHeader(std::uint32_t dataBytes)
{
    file_.write("RIFF", 4);
    putU32(file_, 36u + dataBytes);
    file_.write("WAVE", 4);
    file_.write("fmt ", 4);
    putU32(file_, 16);
    putU16(file_, 1);
    putU16(file_, static_cast<std::uint16_t>(channels_));
    putU32(file_, static_cast<std::uint32_t>(sampleRate_));
    putU32(file_, static_cast<std::uint32_t>(sampleRate_ * channels_ * 2));
    putU16(file_, static_cast<std::uint16_t>(channels_ * 2));
    putU16(file_, 16);
    file_.write("data", 4);
    putU32(file_, dataBytes);
}

void WavWriter::write(const std::int16_t* interleavedSamples,
                      std::size_t sampleCount)
{
    if (!open_ || sampleCount == 0)
        return;
    file_.write(reinterpret_cast<const char*>(interleavedSamples),
                static_cast<std::streamsize>(sampleCount * sizeof(std::int16_t)));
    if (!file_)
        throw std::runtime_error("failed writing WAV file: " + path_.string());
    frames_ += sampleCount / static_cast<std::size_t>(std::max(1, channels_));
    for (std::size_t i = 0; i < sampleCount; ++i) {
        const int value = std::abs(static_cast<int>(interleavedSamples[i]));
        if (value > peak_)
            peak_ = value;
    }
}

void WavWriter::close()
{
    if (!open_)
        return;
    open_ = false;
    const std::uint64_t dataBytes = static_cast<std::uint64_t>(frames_)
        * static_cast<std::uint64_t>(std::max(1, channels_)) * 2u;
    if (dataBytes > 0xFFFFFFFFull)
        throw std::runtime_error("WAV output exceeds 4 GiB limit");
    file_.seekp(0);
    writeHeader(static_cast<std::uint32_t>(dataBytes));
    file_.flush();
    file_.close();
}

std::filesystem::path nextOutputWavPath()
{
    const std::string prefix = "ecwsynth_output_" + currentDate() + "_";
    std::error_code ec;
    std::filesystem::path base = std::filesystem::current_path(ec);
    if (ec)
        base = ".";
    long long maxIndex = 0;
    for (const auto& entry : std::filesystem::directory_iterator(base, ec)) {
        if (ec)
            break;
        if (!entry.is_regular_file(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (name.size() <= prefix.size() + 4 || name.compare(0, prefix.size(), prefix) != 0)
            continue;
        if (name.compare(name.size() - 4, 4, ".wav") != 0)
            continue;
        const std::string digits = name.substr(
            prefix.size(), name.size() - prefix.size() - 4);
        if (digits.empty())
            continue;
        bool numeric = true;
        for (char ch : digits) {
            if (ch < '0' || ch > '9') {
                numeric = false;
                break;
            }
        }
        if (!numeric)
            continue;
        try {
            maxIndex = std::max(maxIndex, std::stoll(digits));
        } catch (...) {
        }
    }
    std::ostringstream name;
    name << prefix << (maxIndex + 1) << ".wav";
    return base / name.str();
}

void WavLogController::start(const std::filesystem::path& path)
{
    if (recorder_)
        stop();
    recorder_ = std::make_unique<WavWriter>(path);
    path_ = path;
    std::cerr << "WAV logging started: " << path.string() << std::endl;
}

void WavLogController::stop()
{
    if (!recorder_)
        return;
    const auto frames = recorder_->frames();
    const auto peak = recorder_->peak();
    const auto path = recorder_->path();
    recorder_->close();
    recorder_.reset();
    std::cerr << "WAV logging stopped: " << path.string() << " (" << frames
              << " frames, " << (static_cast<double>(frames) / 22050.0) << "s, peak="
              << peak << ")" << std::endl;
}

void WavLogController::toggle()
{
    if (recorder_)
        stop();
    else
        start(nextOutputWavPath());
}

void WavLogController::write(const std::int16_t* interleavedSamples,
                             std::size_t sampleCount)
{
    if (recorder_)
        recorder_->write(interleavedSamples, sampleCount);
}

} // namespace ecwcli
