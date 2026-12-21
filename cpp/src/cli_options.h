#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ecwcli {

struct Options {
    std::string driver = "decompiled";
    std::string engine = "auto";
    std::optional<std::string> vxd;
    std::optional<std::string> wdm;
    std::optional<std::string> ecw;

    std::string midi_backend = "auto";
    std::string midi = "0";
    std::vector<std::string> sysex;
    std::string audio = "0";
    std::optional<int> samplerate;
    int prebuffer_ms = 100;
    std::optional<std::string> wav;
    bool no_audio = false;

    std::optional<std::string> midi_file;
    double tail = 1.5;
    bool run = false;
    double seconds = 0.0;
    bool test_note = false;
    int note = 60;
    int velocity = 100;
    double hold = 0.8;

    int reverb = 1;
    int chorus = 1;
    int spatial = 0;

    bool list_devices = false;
    bool help = false;
};

// Returns false and sets error on invalid arguments.
bool parseOptions(int argc, char** argv, Options& options, std::string& error);

void printHelp(const char* program);

std::vector<std::uint8_t> parseHexBytes(const std::string& text);

} // namespace ecwcli
