#include "audio.h"
#include "cli_options.h"
#include "config.h"
#include "midi_in.h"
#include "platform.h"
#include "smf.h"
#include "synth_host.h"
#include "wav.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#include <conio.h>
#else
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace ecwcli {
namespace {

volatile std::sig_atomic_t g_interrupted = 0;

void signalHandler(int)
{
    g_interrupted = 1;
}

// CLOCK_MONOTONIC does not advance while a Linux system is suspended, so a
// resume after lid-close looks like no time passed. CLOCK_BOOTTIME includes the
// suspend interval and lets the realtime loop detect the stall, flush queued
// audio, and re-anchor its schedule. Other platforms keep the steady clock.
#if defined(__linux__) && defined(CLOCK_BOOTTIME)
class PacingClock {
public:
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<PacingClock, duration>;

    static constexpr bool is_steady = true;

    static time_point now() noexcept
    {
        std::timespec ts {};
        if (::clock_gettime(CLOCK_BOOTTIME, &ts) != 0
            && ::clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
            return time_point(duration {});
        }
        const auto nanos = static_cast<std::int64_t>(ts.tv_sec) * 1000000000LL
            + static_cast<std::int64_t>(ts.tv_nsec);
        return time_point(duration(nanos));
    }
};
using AudioPacingClock = PacingClock;
#else
using AudioPacingClock = std::chrono::steady_clock;
#endif

#if defined(_WIN32)
class HighResolutionTimer {
public:
    HighResolutionTimer()
    {
        if (timeBeginPeriod(1) == TIMERR_NOERROR)
            active_ = true;
    }

    ~HighResolutionTimer()
    {
        if (active_)
            timeEndPeriod(1);
    }

private:
    bool active_ = false;
};
#endif

class ConsoleKeys {
public:
    ConsoleKeys()
    {
#if !defined(_WIN32)
        if (::isatty(STDIN_FILENO)) {
            if (tcgetattr(STDIN_FILENO, &saved_) == 0) {
                termios raw = saved_;
                raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
                raw.c_cc[VMIN] = 0;
                raw.c_cc[VTIME] = 0;
                if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
                    rawMode_ = true;
            }
        }
#endif
    }

    ~ConsoleKeys()
    {
#if !defined(_WIN32)
        if (rawMode_)
            tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
#endif
    }

    void poll(std::vector<char>& keys)
    {
#if defined(_WIN32)
        while (_kbhit()) {
            const int ch = _getch();
            if (ch == 3)
                g_interrupted = 1;
            else
                keys.push_back(static_cast<char>(ch));
        }
#else
        if (!rawMode_)
            return;
        for (;;) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(STDIN_FILENO, &set);
            timeval timeout { 0, 0 };
            if (::select(STDIN_FILENO + 1, &set, nullptr, nullptr, &timeout) <= 0)
                break;
            char ch = 0;
            const ssize_t got = ::read(STDIN_FILENO, &ch, 1);
            if (got <= 0)
                break;
            if (ch == '\x03')
                g_interrupted = 1;
            else
                keys.push_back(ch);
        }
#endif
    }

private:
#if !defined(_WIN32)
    termios saved_ {};
    bool rawMode_ = false;
#endif
};

std::string baseName(const std::string& path)
{
    std::filesystem::path p(path);
    const auto name = p.filename().string();
    return name.empty() ? path : name;
}

std::filesystem::path resolveDefaultAsset(
    const std::filesystem::path& relative)
{
    if (const auto found = findRelativeFile(relative))
        return *found;
    return relative;
}

void applyConfig(const Config& config, Options& options)
{
    if (config.driver)
        options.driver = *config.driver;
    if (config.engine)
        options.engine = *config.engine;
    if (config.vxd)
        options.vxd = pathToString(resolveConfigPath(config, *config.vxd));
    if (config.wdm)
        options.wdm = pathToString(resolveConfigPath(config, *config.wdm));
    if (config.ecw)
        options.ecw = pathToString(resolveConfigPath(config, *config.ecw));
    if (config.midi_backend)
        options.midi_backend = *config.midi_backend;
    if (config.midi)
        options.midi = *config.midi;
    if (config.audio)
        options.audio = *config.audio;
    if (config.samplerate)
        options.samplerate = *config.samplerate;
    if (config.prebuffer_ms)
        options.prebuffer_ms = *config.prebuffer_ms;
    if (config.reverb)
        options.reverb = *config.reverb;
    if (config.chorus)
        options.chorus = *config.chorus;
    if (config.spatial)
        options.spatial = *config.spatial;
}

void printDevices()
{
    const auto midis = listMidiInputDevices();
    std::cout << "MIDI inputs (native, 0-based index):\n";
    if (midis.empty())
        std::cout << "  (none)\n";
    for (const auto& device : midis)
        std::cout << "  " << device.index << ": " << device.name << "\n";
    std::cout << "\nAudio outputs (native stereo outputs, 0-based index):\n";
    const auto outputs = listAudioDevices();
    if (outputs.empty())
        std::cout << "  (none)\n";
    for (const auto& device : outputs) {
        std::cout << "  " << device.index << ": " << device.name
                  << "  (" << device.defaultRate << " Hz)";
        if (device.isDefault)
            std::cout << " *system default*";
        std::cout << "\n";
    }
}

std::uint32_t noteDword(bool on, int note, int velocity)
{
    const std::uint32_t status = on ? 0x90u : 0x80u;
    return status
        | (static_cast<std::uint32_t>(note & 0x7F) << 8)
        | (static_cast<std::uint32_t>(velocity & 0x7F) << 16);
}

int runMidiFile(const Options& options, SynthHost& synth, double seconds)
{
    MidiFileData data;
    try {
        data = loadMidiFile(*options.midi_file);
    } catch (const std::exception& error) {
        std::cerr << "MIDI file error: " << error.what() << std::endl;
        return 2;
    }

    long long totalFrames = 0;
    if (seconds > 0.0) {
        totalFrames = std::llrint(seconds * kSampleRate);
    } else {
        const long long tailFrames = std::llrint(
            std::max(0.0, options.tail) * kSampleRate);
        const long long lastEventFrame = data.events.empty()
            ? 0 : data.events.back().frame;
        const long long timelineFrames = std::llrint(
            data.timelineSeconds * kSampleRate);
        totalFrames = std::max(lastEventFrame, timelineFrames) + tailFrames;
    }
    if (totalFrames <= 0)
        totalFrames = 1;

    WavWriter recorder(*options.wav);
    std::size_t eventIndex = 0;
    long long sentEvents = 0;
    long long unhandledSysex = 0;
    long long position = 0;
    std::int16_t block[kSamplesPerBlock] {};
    try {
        while (position < totalFrames) {
            const long long blockEnd = position + kFramesPerBlock;
            while (eventIndex < data.events.size()
                   && data.events[eventIndex].frame < blockEnd) {
                const auto& event = data.events[eventIndex];
                bool handled = true;
                if (event.isSysex)
                    handled = synth.sendMidiEventBytes(event.sysex);
                else
                    synth.sendMidiEventInt(event.dword);
                if (!handled)
                    ++unhandledSysex;
                ++eventIndex;
                ++sentEvents;
            }
            synth.renderBlock(block);
            const long long remaining = totalFrames - position;
            const std::size_t frames = static_cast<std::size_t>(
                std::min<long long>(kFramesPerBlock, remaining));
            recorder.write(block, frames * 2);
            position += kFramesPerBlock;
        }
    } catch (const std::exception& error) {
        std::cerr << "Render error: " << error.what() << std::endl;
        return 2;
    }
    recorder.close();

    if (data.skipped)
        std::cerr << "Note: skipped " << data.skipped
                  << " unsupported MIDI message(s)." << std::endl;
    if (unhandledSysex)
        std::cerr << "Note: " << unhandledSysex
                  << " SysEx message(s) not supported by the driver synth; "
                  << "GM System On/Off reset is translated." << std::endl;
    std::cerr << "Wrote " << recorder.path().string() << " (" << recorder.frames()
              << " frames, "
              << (static_cast<double>(recorder.frames()) / kSampleRate)
              << "s, peak=" << recorder.peak() << ", midi events=" << sentEvents
              << "/" << data.events.size() << ")" << std::endl;
    return 0;
}

int runRealtime(const Options& options, SynthHost& synth,
                MidiInput* midiInput, AudioStream* audioStream,
                int outputRate, LinearResampler* resampler, double seconds)
{
    (void)outputRate;
#if defined(_WIN32)
    // Default Windows timer resolution (15.6 ms) overshoots the 11.6 ms
    // 22050 Hz block period and starves the audio queue; request 1 ms.
    HighResolutionTimer timerResolution;
#endif
    const long long framesTarget = seconds > 0.0
        ? std::llrint(seconds * kSampleRate) : -1;
    const long long holdBlocks = std::llrint(
        options.hold * kSampleRate / kFramesPerBlock);
    bool noteOffSent = false;
    const bool liveMidi = midiInput != nullptr && !options.test_note;
    WavLogController wavLogger;
    if (options.wav)
        wavLogger.start(*options.wav);

    ConsoleKeys keys;
    std::int16_t block[kSamplesPerBlock] {};
    const auto blockDuration =
        std::chrono::duration_cast<AudioPacingClock::duration>(
            std::chrono::duration<double>(
                static_cast<double>(kFramesPerBlock) / kSampleRate));
    const auto maxLag = blockDuration * 2;
    auto scheduleBase = AudioPacingClock::now();
    bool sysexWarned = false;
    long long midiMessages = 0;
    long long blockIndex = 0;
    try {
        for (;;) {
            if (framesTarget >= 0
                && blockIndex * kFramesPerBlock >= framesTarget)
                break;
            if (g_interrupted)
                break;

            std::vector<char> typed;
            keys.poll(typed);
            for (char ch : typed) {
                if (ch == 'w' || ch == 'W')
                    wavLogger.toggle();
            }
            if (g_interrupted)
                break;

            if (options.test_note) {
                if (blockIndex == 0)
                    synth.sendMidi(noteDword(true, options.note, options.velocity));
                if (!noteOffSent && blockIndex >= holdBlocks) {
                    synth.sendMidi(noteDword(false, options.note, 0));
                    noteOffSent = true;
                }
            } else if (midiInput) {
                std::vector<MidiInputMessage> messages;
                midiInput->drain(messages);
                midiMessages += static_cast<long long>(messages.size());
                for (const auto& message : messages) {
                    bool handled = true;
                    if (message.isSysex)
                        handled = synth.sendMidiEventBytes(message.sysex);
                    else
                        synth.sendMidiEventInt(message.dword);
                    if (!handled && !sysexWarned) {
                        std::cerr
                            << "Note: SysEx message not supported by the driver synth; "
                            << "GM System On/Off reset is translated." << std::endl;
                        sysexWarned = true;
                    }
                }
            }

            synth.renderBlock(block);
            std::size_t frames = kFramesPerBlock;
            if (framesTarget >= 0) {
                const long long remaining = framesTarget
                    - blockIndex * kFramesPerBlock;
                if (remaining <= 0)
                    break;
                frames = static_cast<std::size_t>(
                    std::min<long long>(kFramesPerBlock, remaining));
            }
            wavLogger.write(block, frames * 2);

            std::vector<std::int16_t> resampled;
            const std::int16_t* outputSamples = block;
            std::size_t outputSampleCount = frames * 2;
            if (resampler != nullptr && audioStream != nullptr) {
                resampled = resampler->process(block, frames);
                outputSamples = resampled.data();
                outputSampleCount = resampled.size();
            }
            if (audioStream != nullptr && outputSampleCount > 0)
                audioStream->write(outputSamples, outputSampleCount);

            if (audioStream != nullptr || liveMidi) {
                const auto now = AudioPacingClock::now();
                const auto target = scheduleBase
                    + blockDuration * (blockIndex + 1);
                if (now - target > maxLag) {
                    // Fell behind schedule (scheduling stall, xrun recovery
                    // or device pause). Do not render/write catch-up blocks
                    // back-to-back; that leaves a permanent audio backlog and
                    // permanently higher latency. Drop queued audio and
                    // re-anchor pacing to now.
                    if (audioStream != nullptr)
                        audioStream->resync();
                    scheduleBase += now - target;
                } else if (target > now) {
                    std::this_thread::sleep_until(target);
                }
            }
            ++blockIndex;
        }
    } catch (const std::exception& error) {
        std::cerr << "Realtime error: " << error.what() << std::endl;
        wavLogger.stop();
        return 2;
    }
    if (g_interrupted)
        std::cerr << "\nStopped." << std::endl;
    if (midiInput != nullptr)
        std::cerr << "MIDI messages received: " << midiMessages << std::endl;
    wavLogger.stop();
    return 0;
}

} // namespace

int runCli(int argc, char** argv)
{
    Options options;
    if (const auto configPath = findConfigFile(executableDirectory())) {
        Config config;
        std::string configError;
        if (!loadConfig(*configPath, config, configError)) {
            std::cerr << "Config warning (" << pathToString(*configPath)
                      << "): " << configError << std::endl;
        } else {
            applyConfig(config, options);
        }
    }
    std::string parseError;
    if (!parseOptions(argc, argv, options, parseError)) {
        std::cerr << argv[0] << ": error: " << parseError << std::endl;
        return 2;
    }
    if (options.help) {
        printHelp(argv[0]);
        return 0;
    }
    if (argc <= 1) {
        printHelp(argv[0]);
        return 0;
    }
    if (options.list_devices) {
        printDevices();
        return 0;
    }
    if (options.midi_file) {
        if (!options.wav) {
            std::cerr << argv[0]
                      << ": error: --midi-file requires --wav PATH" << std::endl;
            return 2;
        }
        if (options.test_note) {
            std::cerr << argv[0]
                      << ": error: --midi-file cannot be combined with --test-note"
                      << std::endl;
            return 2;
        }
    }
    if (options.no_audio && !options.wav && !options.midi_file) {
        std::cerr << argv[0]
                  << ": error: --no-audio requires --wav or --midi-file"
                  << std::endl;
        return 2;
    }
    // --engine unicorn is only meaningful in the Python CLI; C++ builds always
    // run the native engine, so accept it as a no-op.
    double seconds = options.seconds;
    if (seconds <= 0.0 && options.test_note)
        seconds = 2.0;

    std::unique_ptr<MidiInput> midiInput;
    MidiInputDevice midiDevice;
    std::string midiName;
    if (!options.test_note && !options.midi_file) {
        std::string error;
        if (!selectMidiInputDevice(options.midi, midiDevice, error)) {
            std::cerr << "MIDI input error: " << error << std::endl;
            return 2;
        }
        midiInput = openMidiInput(midiDevice, error);
        if (!midiInput) {
            std::cerr << "MIDI input error: " << error << std::endl;
            return 2;
        }
        midiName = midiDevice.name;
    }

    const bool wdm = options.driver == "wdm";
    const bool decompiled = options.driver == "decompiled";
    const bool explicitVxd = !decompiled && options.vxd.has_value();
    const auto vxdPath = explicitVxd
        ? std::filesystem::path(*options.vxd)
        : resolveDefaultAsset("driver/CTAUD9X.VXD");
    const auto wdmPath = wdm && options.wdm
        ? std::filesystem::path(*options.wdm)
        : resolveDefaultAsset("driver/CTAUD2K.SYS");
    const auto ecwPath = options.ecw
        ? std::filesystem::path(*options.ecw)
        : resolveDefaultAsset("driver/DEFAULT.ECW");
    const EngineMode engineMode = wdm
        ? EngineMode::native
        : ((options.driver == "vxd" && explicitVxd)
               ? EngineMode::native
               : EngineMode::decompiled);
    const auto driverPath = wdm ? wdmPath : vxdPath;
    const auto driverLabel = wdm
        ? baseName(pathToString(driverPath))
        : (engineMode == EngineMode::native
               ? baseName(pathToString(driverPath))
               : std::string("compiled CTAUD9X synth"));

    std::unique_ptr<SynthHost> synth;
    try {
        const char* engineLabel = plannedEngineLabel(
            wdm ? DriverKind::wdm : DriverKind::vxd, engineMode);
        std::cerr << "Loading " << driverLabel << " (" << engineLabel
                  << ") and ECW bank...\n";
        const auto t0 = std::chrono::steady_clock::now();
        synth = std::make_unique<SynthHost>(
            wdm ? DriverKind::wdm : DriverKind::vxd, engineMode, driverPath,
            ecwPath);
        const double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        std::cerr << "Synth ready in " << elapsed
                  << "s (22,050 Hz stereo int16)" << std::endl;
        synth->setEffects(options.reverb, options.chorus, options.spatial);
        if (options.reverb || options.chorus || options.spatial) {
            const auto fx = synth->getEffects();
            std::cerr << "Software effects: reverb=" << fx.reverb
                      << " chorus=" << fx.chorus << " spatial=" << fx.spatial
                      << std::endl;
        }
    } catch (const std::exception& error) {
        std::cerr << "Synth load error: " << error.what() << std::endl;
        return 2;
    }

    for (const auto& sysexHex : options.sysex) {
        try {
            const auto sysex = parseHexBytes(sysexHex);
            const bool handled = synth->sendSysex(sysex);
            if (!handled) {
                std::cerr << "Note: SysEx not supported by the driver synth; "
                          << "GM System On/Off reset is translated." << std::endl;
            }
        } catch (const std::exception& error) {
            std::cerr << "SysEx error: " << error.what() << std::endl;
            synth->close();
            return 2;
        }
    }

    if (options.midi_file)
        return runMidiFile(options, *synth, seconds);

    std::unique_ptr<AudioStream> audioStream;
    int outputRate = kSampleRate;
    std::string audioName;
    std::unique_ptr<LinearResampler> resampler;
    if (!options.no_audio) {
        AudioDevice device;
        std::string error;
        if (!selectAudioDevice(options.audio, device, error)) {
            if (options.wav) {
                std::cerr << "Audio output unavailable (" << error
                          << "); continuing with WAV only." << std::endl;
            } else {
                std::cerr << "Audio output error: " << error << std::endl;
                synth->close();
                return 2;
            }
        } else {
            audioStream = openAudioStream(device, options.samplerate, outputRate,
                                          error, options.prebuffer_ms);
            if (!audioStream) {
                if (options.wav) {
                    std::cerr << "Audio output unavailable (" << error
                              << "); continuing with WAV only." << std::endl;
                } else {
                    std::cerr << "Audio output error: " << error << std::endl;
                    synth->close();
                    return 2;
                }
            } else {
                audioName = device.name;
                if (outputRate != kSampleRate)
                    resampler = std::make_unique<LinearResampler>(kSampleRate,
                                                                  outputRate);
            }
        }
    }

    if (midiInput) {
        std::string error;
        if (!midiInput->start(error)) {
            std::cerr << "MIDI input error: " << error << std::endl;
            if (audioStream)
                audioStream->close();
            synth->close();
            return 2;
        }
        std::cerr << "MIDI input (native): " << midiName << std::endl;
    }
    if (audioStream) {
        std::cerr << "Audio output: " << audioName << " @ " << outputRate
                  << " Hz";
        const std::string timing = audioStream->timingInfo();
        if (!timing.empty())
            std::cerr << " (" << timing << ")";
        std::cerr << std::endl;
    }
    else if (options.wav)
        std::cerr << "Audio output: disabled/unavailable (WAV only)" << std::endl;
    if (options.test_note)
        std::cerr << "Playing test note " << options.note << " for " << seconds
                  << "s..." << std::endl;
    else
        std::cerr << "Ready. Playing MIDI input; press W to toggle WAV logging, "
                  << "Ctrl+C to stop." << std::endl;

    std::signal(SIGINT, signalHandler);
    const int result = runRealtime(options, *synth,
                                   midiInput ? midiInput.get() : nullptr,
                                   audioStream ? audioStream.get() : nullptr,
                                   outputRate,
                                   resampler ? resampler.get() : nullptr,
                                   seconds);
    if (midiInput)
        midiInput->stop();
    if (audioStream)
        audioStream->close();
    synth->close();
    return result;
}

} // namespace ecwcli

int main(int argc, char** argv)
{
    try {
        return ecwcli::runCli(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "fatal: %s\n", error.what());
        return 1;
    }
}
