#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ecwcli {

struct MidiInputDevice {
    int index = 0;
    std::string id;
    std::string name;
    bool isDefault = false;
};

struct MidiInputMessage {
    bool isSysex = false;
    std::uint32_t dword = 0;
    std::vector<std::uint8_t> sysex;
};

std::vector<MidiInputDevice> listMidiInputDevices();
bool selectMidiInputDevice(const std::string& spec, MidiInputDevice& out,
                           std::string& error);

class MidiInput {
public:
    virtual ~MidiInput() = default;
    virtual bool start(std::string& error) = 0;
    virtual void stop() = 0;
    virtual void drain(std::vector<MidiInputMessage>& out) = 0;
};

std::unique_ptr<MidiInput> openMidiInput(const MidiInputDevice& device,
                                         std::string& error);

} // namespace ecwcli
