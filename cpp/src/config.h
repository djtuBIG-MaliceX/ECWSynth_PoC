#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace ecwcli {

// Optional config.ini overrides shared by the C++ CLI and VST2 plugin.
// Command-line options (CLI) and explicit environment variables (VST2)
// override values loaded from this file.
struct Config {
    std::filesystem::path filePath;
    std::filesystem::path baseDirectory;

    std::optional<std::string> driver;
    std::optional<std::string> engine;
    std::optional<std::string> vxd;
    std::optional<std::string> wdm;
    std::optional<std::string> ecw;
    std::optional<std::string> midi_backend;
    std::optional<std::string> midi;
    std::optional<std::string> audio;
    std::optional<int> samplerate;
    std::optional<int> prebuffer_ms;
    std::optional<int> reverb;
    std::optional<int> chorus;
    std::optional<int> spatial;
    std::optional<float> gain; // normalized 0..1 (config accepts 0..100 percent)
};

// Finds config.ini using the shared asset search order: ECWSYNTH_CONFIG
// override first, then primaryDirectory and its ancestors, then the current
// working directory.
std::optional<std::filesystem::path> findConfigFile(
    const std::filesystem::path& primaryDirectory);

// Parses an INI-style key=value config file. Supports #/; comments and
// optional [section] headers. Returns false and sets error on the first
// malformed entry; out is untouched on failure.
bool loadConfig(const std::filesystem::path& path, Config& out,
                std::string& error);

// Resolves a path from config relative to the config file directory (falling
// back to the current working directory, then the config directory path).
std::filesystem::path resolveConfigPath(const Config& config,
                                        const std::string& value);

} // namespace ecwcli
