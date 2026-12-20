#include "cli_options.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ecwcli {
namespace {

std::string toLower(std::string value)
{
    for (char& ch : value)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

bool parseDouble(const std::string& text, double& out)
{
    try {
        std::size_t used = 0;
        const double value = std::stod(text, &used);
        if (used != text.size() || !std::isfinite(value))
            return false;
        out = value;
        return true;
    } catch (...) {
        return false;
    }
}

bool parseInt(const std::string& text, int& out)
{
    try {
        std::size_t used = 0;
        const long long value = std::stoll(text, &used);
        if (used != text.size() || value < -2147483647LL || value > 2147483647LL)
            return false;
        out = static_cast<int>(value);
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace

bool parseOptions(int argc, char** argv, Options& options, std::string& error)
{
    auto requireValue = [&](int& index, const std::string& option,
                            const std::string& equalsValue,
                            bool hasEquals, std::string& value) -> bool {
        if (hasEquals) {
            value = equalsValue;
            return true;
        }
        if (index + 1 >= argc) {
            error = "option " + option + " requires a value";
            return false;
        }
        value = argv[++index];
        return true;
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help" || arg == "--usage"
            || arg == "-?" || arg == "/?") {
            options.help = true;
            continue;
        }
        if (arg.rfind("--", 0) != 0) {
            error = "unrecognized argument: " + arg;
            return false;
        }
        std::string name = arg;
        std::string inlineValue;
        bool hasEquals = false;
        const std::size_t equal = arg.find('=');
        if (equal != std::string::npos) {
            name = arg.substr(0, equal);
            inlineValue = arg.substr(equal + 1);
            hasEquals = true;
        }
        std::string value;
        if (name == "--run") {
            options.run = true;
        } else if (name == "--no-audio") {
            options.no_audio = true;
        } else if (name == "--test-note") {
            options.test_note = true;
        } else if (name == "--list-devices") {
            options.list_devices = true;
        } else if (name == "--driver") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.driver = toLower(value);
            if (options.driver != "vxd" && options.driver != "wdm"
                && options.driver != "decompiled") {
                error = "--driver must be vxd, wdm, or decompiled";
                return false;
            }
        } else if (name == "--engine") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.engine = toLower(value);
            if (options.engine != "auto" && options.engine != "native"
                && options.engine != "unicorn") {
                error = "--engine must be auto, native, or unicorn";
                return false;
            }
        } else if (name == "--vxd") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.vxd = value;
        } else if (name == "--wdm") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.wdm = value;
        } else if (name == "--ecw") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.ecw = value;
        } else if (name == "--midi-backend") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.midi_backend = toLower(value);
            if (options.midi_backend != "auto" && options.midi_backend != "rtmidi") {
                error = "--midi-backend must be auto or rtmidi";
                return false;
            }
        } else if (name == "--midi") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.midi = value;
        } else if (name == "--sysex") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.sysex.push_back(value);
        } else if (name == "--audio") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.audio = value;
        } else if (name == "--samplerate") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            int rate = 0;
            if (!parseInt(value, rate) || rate <= 0) {
                error = "--samplerate must be a positive integer";
                return false;
            }
            options.samplerate = rate;
        } else if (name == "--prebuffer-ms") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            int ms = 0;
            if (!parseInt(value, ms) || ms < 0 || ms > 2000) {
                error = "--prebuffer-ms must be 0..2000";
                return false;
            }
            options.prebuffer_ms = ms;
        } else if (name == "--wav") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.wav = value;
        } else if (name == "--midi-file") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            options.midi_file = value;
        } else if (name == "--tail") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            if (!parseDouble(value, options.tail)) {
                error = "--tail must be a number";
                return false;
            }
        } else if (name == "--seconds") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            if (!parseDouble(value, options.seconds)) {
                error = "--seconds must be a number";
                return false;
            }
        } else if (name == "--note") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            if (!parseInt(value, options.note)) {
                error = "--note must be an integer";
                return false;
            }
        } else if (name == "--velocity") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            if (!parseInt(value, options.velocity)) {
                error = "--velocity must be an integer";
                return false;
            }
        } else if (name == "--hold") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            if (!parseDouble(value, options.hold)) {
                error = "--hold must be a number";
                return false;
            }
        } else if (name == "--reverb" || name == "--chorus" || name == "--spatial") {
            if (!requireValue(i, name, inlineValue, hasEquals, value))
                return false;
            int amount = 0;
            if (!parseInt(value, amount) || amount < 0 || amount > 3) {
                error = name + " must be 0..3";
                return false;
            }
            if (name == "--reverb")
                options.reverb = amount;
            else if (name == "--chorus")
                options.chorus = amount;
            else
                options.spatial = amount;
        } else {
            error = "unrecognized option: " + name;
            return false;
        }
    }
    return true;
}

void printHelp(const char* program)
{
    std::cout
        << "Usage: " << program << " [options]\n\n"
        << "Creative S/W Synth C++ CLI host. Uses the compiled CTAUD9X synth engine\n"
        << "(default) or CTAUD2K.SYS (--driver wdm), loads DEFAULT.ECW, accepts live MIDI\n"
        << "or a Standard MIDI File, and plays 22,050 Hz stereo audio or writes WAV files.\n\n"
        << "Driver / bank options:\n"
        << "  --driver decompiled|vxd|wdm\n"
        << "                         Engine: decompiled (compiled CTAUD9X, default), vxd (CTAUD9X.VXD; with --vxd, mapped native loader), or wdm (CTAUD2K.SYS)\n"
        << "  --engine auto|native|unicorn\n"
        << "                         Execution backend (C++ builds always use the native engine; unicorn is a no-op)\n"
        << "  --vxd PATH             CTAUD9X.VXD; with --driver vxd selects the mapped native VxD loader (optional)\n"
        << "  --wdm PATH             Path to CTAUD2K.SYS\n"
        << "  --ecw PATH             Path to ECW bank (default: driver/DEFAULT.ECW)\n\n"
        << "MIDI / audio options:\n"
        << "  --midi-backend auto|rtmidi  Accepted for CLI parity (live MIDI is platform-native)\n"
        << "  --midi INDEX|NAME      MIDI input device index (0-based) or name substring (default: 0)\n"
        << "  --sysex HEX            Send SysEx at startup (repeatable; GM reset is translated)\n"
        << "  --audio INDEX|NAME     Audio output device index (0-based) or name substring (default: 0)\n"
        << "  --samplerate HZ        Output sample rate (default: 22050, else resample)\n"
        << "  --prebuffer-ms MS      Audio queue prefill before playback (default: 100)\n"
        << "  --wav PATH             Write WAV during live run, or offline with --midi-file/--test-note\n"
        << "  --no-audio             Do not open an audio output device\n\n"
        << "Render / test options:\n"
        << "  --midi-file PATH       Render a Standard MIDI File offline (requires --wav)\n"
        << "  --tail SECONDS         Seconds after last MIDI-file event (default: 1.5)\n"
        << "  --run                  Run live using default/explicit MIDI and audio devices\n"
        << "  --seconds SECONDS      Run duration (0 = until Ctrl+C; test note defaults to 2s)\n"
        << "  --test-note            Send a scheduled note-on/note-off instead of live MIDI\n"
        << "  --note N               Test note number 0-127 (default: 60)\n"
        << "  --velocity V           Test note velocity 0-127 (default: 100)\n"
        << "  --hold SECONDS         Test note hold time (default: 0.8)\n\n"
        << "Software synth effects:\n"
        << "  --reverb 0-3           Driver reverb level (default: 0)\n"
        << "  --chorus 0-3           Driver chorus level (default: 0)\n"
        << "  --spatial 0-3          Spatializer mode (default: 0)\n\n"
        << "Config file:\n"
        << "  Optional config.ini next to the executable (or an ancestor, then CWD)\n"
        << "  supplies defaults; command-line options override it. Keys: driver,\n"
        << "  engine, vxd, wdm, ecw, midi_backend, midi, audio, samplerate,\n"
        << "  prebuffer_ms, reverb, chorus, spatial. The VST2 plugin reads the same\n"
        << "  file next to ECWSynth.dll (plus gain, and samplerate as its initial\n"
        << "  host-rate fallback). engine=unicorn is a no-op for C++ builds.\n\n"
        << "Other:\n"
        << "  --list-devices         List MIDI input and stereo audio output devices\n"
        << "  -h, --help, --usage    Print this help message and exit\n\n"
        << "Examples:\n"
        << "  " << program << " --wav out.wav --test-note --seconds 1.2 --note 60 --no-audio\n"
        << "  " << program << " --driver wdm --wav wdm.wav --test-note --seconds 1.2 --no-audio\n"
        << "  " << program << " --wav song.wav --midi-file song.mid --no-audio\n"
        << "  " << program << " --run --reverb 2 --chorus 1\n"
        << "  " << program << " --wav session.wav --run\n"
        << "  " << program << " --list-devices\n";
}

std::vector<std::uint8_t> parseHexBytes(const std::string& text)
{
    std::string normalized;
    normalized.reserve(text.size());
    for (char ch : text) {
        if (ch == ',' || ch == ':' || ch == '-')
            normalized.push_back(' ');
        else
            normalized.push_back(ch);
    }
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < normalized.size()) {
        while (start < normalized.size()
               && std::isspace(static_cast<unsigned char>(normalized[start])))
            ++start;
        if (start >= normalized.size())
            break;
        std::size_t end = start;
        while (end < normalized.size()
               && !std::isspace(static_cast<unsigned char>(normalized[end])))
            ++end;
        parts.push_back(normalized.substr(start, end - start));
        start = end;
    }
    if (parts.empty())
        throw std::invalid_argument("empty hex byte string");
    auto hexValue = [](char ch) -> int {
        if (ch >= '0' && ch <= '9')
            return ch - '0';
        if (ch >= 'a' && ch <= 'f')
            return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F')
            return ch - 'A' + 10;
        return -1;
    };
    std::string tokens = parts.size() == 1 && parts[0].size() > 2
        ? parts[0] : std::string();
    std::vector<std::uint8_t> out;
    if (!tokens.empty()) {
        if (tokens.size() >= 2 && tokens[0] == '0'
            && (tokens[1] == 'x' || tokens[1] == 'X'))
            tokens.erase(0, 2);
        if (tokens.size() % 2 != 0)
            throw std::invalid_argument("odd-length hex string");
        for (std::size_t i = 0; i < tokens.size(); i += 2) {
            const int hi = hexValue(tokens[i]);
            const int lo = hexValue(tokens[i + 1]);
            if (hi < 0 || lo < 0)
                throw std::invalid_argument("invalid hex bytes");
            out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
        }
    } else {
        for (const auto& part : parts) {
            std::string token = part;
            if (token.size() >= 2 && token[0] == '0'
                && (token[1] == 'x' || token[1] == 'X'))
                token.erase(0, 2);
            if (token.size() != 2) {
                // A single compact token of even length is already handled above;
                // anything else is malformed.
                throw std::invalid_argument("each hex byte must have two digits");
            }
            const int hi = hexValue(token[0]);
            const int lo = hexValue(token[1]);
            if (hi < 0 || lo < 0)
                throw std::invalid_argument("invalid hex byte");
            out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
        }
    }
    return out;
}

} // namespace ecwcli
