#include "config.h"

#include "platform.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <utility>

namespace ecwcli {
namespace {

std::string trim(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string toLower(std::string value)
{
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

std::string normalizeKey(const std::string& key)
{
    std::string normalized = toLower(key);
    for (char& ch : normalized) {
        if (ch == '-')
            ch = '_';
    }
    return normalized;
}

bool parseInt(const std::string& text, long long& out)
{
    if (text.empty())
        return false;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0')
        return false;
    out = value;
    return true;
}

bool parseDouble(const std::string& text, double& out)
{
    if (text.empty())
        return false;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

} // namespace

std::optional<std::filesystem::path> findConfigFile(
    const std::filesystem::path& primaryDirectory)
{
    if (const auto overridePath = getEnvironment("ECWSYNTH_CONFIG")) {
        if (!overridePath->empty()) {
            const auto path = stringToPath(*overridePath);
            std::error_code ec;
            if (std::filesystem::is_regular_file(path, ec))
                return path;
            return std::nullopt;
        }
    }
    return findRelativeFile("config.ini", primaryDirectory);
}

bool loadConfig(const std::filesystem::path& path, Config& out,
                std::string& error)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open config file";
        return false;
    }

    Config parsed;
    parsed.filePath = path;
    std::error_code ec;
    const auto absolutePath = std::filesystem::absolute(path, ec);
    parsed.baseDirectory = (ec ? path : absolutePath).parent_path();

    std::string line;
    int lineNumber = 0;
    while (std::getline(file, line)) {
        ++lineNumber;
        if (lineNumber == 1 && line.size() >= 3
            && static_cast<unsigned char>(line[0]) == 0xEF
            && static_cast<unsigned char>(line[1]) == 0xBB
            && static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';')
            continue;
        if (line.front() == '[' && line.back() == ']')
            continue;
        const auto equal = line.find('=');
        if (equal == std::string::npos) {
            error = "line " + std::to_string(lineNumber)
                + ": expected key=value";
            return false;
        }
        const std::string key = normalizeKey(trim(line.substr(0, equal)));
        std::string value = trim(line.substr(equal + 1));
        if (value.size() >= 2
            && ((value.front() == '"' && value.back() == '"')
                || (value.front() == '\'' && value.back() == '\''))) {
            value = value.substr(1, value.size() - 2);
        }
        if (key.empty()) {
            error = "line " + std::to_string(lineNumber) + ": empty key";
            return false;
        }

        auto invalid = [&](const char* expected) {
            error = "line " + std::to_string(lineNumber) + ": invalid value for '"
                + key + "' (expected " + expected + ")";
            return false;
        };

        if (key == "driver") {
            const std::string lowered = toLower(value);
            if (lowered != "vxd" && lowered != "wdm" && lowered != "decompiled")
                return invalid("vxd, wdm, or decompiled");
            parsed.driver = lowered;
        } else if (key == "engine") {
            const std::string lowered = toLower(value);
            if (lowered != "auto" && lowered != "native" && lowered != "unicorn")
                return invalid("auto, native, or unicorn");
            parsed.engine = lowered;
        } else if (key == "vxd") {
            parsed.vxd = value.empty() ? std::nullopt
                                       : std::optional<std::string>(value);
        } else if (key == "wdm") {
            parsed.wdm = value.empty() ? std::nullopt
                                       : std::optional<std::string>(value);
        } else if (key == "ecw") {
            parsed.ecw = value.empty() ? std::nullopt
                                       : std::optional<std::string>(value);
        } else if (key == "midi_backend") {
            const std::string lowered = toLower(value);
            if (lowered != "auto" && lowered != "rtmidi")
                return invalid("auto or rtmidi");
            parsed.midi_backend = lowered;
        } else if (key == "midi") {
            parsed.midi = value.empty() ? std::nullopt
                                        : std::optional<std::string>(value);
        } else if (key == "audio") {
            parsed.audio = value.empty() ? std::nullopt
                                         : std::optional<std::string>(value);
        } else if (key == "samplerate" || key == "sample_rate") {
            long long rate = 0;
            if (!parseInt(value, rate) || rate <= 0 || rate > 768000)
                return invalid("a positive integer sample rate");
            parsed.samplerate = static_cast<int>(rate);
        } else if (key == "prebuffer_ms" || key == "prebuffer") {
            long long ms = 0;
            if (!parseInt(value, ms) || ms < 0 || ms > 2000)
                return invalid("an integer 0..2000");
            parsed.prebuffer_ms = static_cast<int>(ms);
        } else if (key == "reverb" || key == "chorus" || key == "spatial") {
            long long amount = 0;
            if (!parseInt(value, amount) || amount < 0 || amount > 3)
                return invalid("an integer 0..3");
            const int v = static_cast<int>(amount);
            if (key == "reverb")
                parsed.reverb = v;
            else if (key == "chorus")
                parsed.chorus = v;
            else
                parsed.spatial = v;
        } else if (key == "gain") {
            double percent = 0.0;
            if (!parseDouble(value, percent) || percent < 0.0 || percent > 100.0)
                return invalid("a number 0..100 (percent)");
            parsed.gain = static_cast<float>(percent / 100.0);
        }
        // Unknown keys are ignored for forward compatibility.
    }

    out = std::move(parsed);
    return true;
}

std::filesystem::path resolveConfigPath(const Config& config,
                                        const std::string& value)
{
    std::filesystem::path path = stringToPath(value);
    if (path.is_absolute())
        return path;
    std::error_code ec;
    if (!config.baseDirectory.empty()) {
        const auto candidate = config.baseDirectory / path;
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
    }
    const auto cwdCandidate = std::filesystem::current_path(ec) / path;
    if (!ec && std::filesystem::is_regular_file(cwdCandidate, ec))
        return cwdCandidate;
    if (!config.baseDirectory.empty())
        return config.baseDirectory / path;
    return path;
}

} // namespace ecwcli
