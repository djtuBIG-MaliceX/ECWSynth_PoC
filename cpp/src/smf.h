#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace ecwcli {

struct MidiFileEvent {
    long long frame = 0;
    bool isSysex = false;
    std::uint32_t dword = 0;
    std::vector<std::uint8_t> sysex;
};

struct MidiFileData {
    std::vector<MidiFileEvent> events;
    int skipped = 0;
    double timelineSeconds = 0.0;
};

MidiFileData loadMidiFile(const std::filesystem::path& path);

} // namespace ecwcli
