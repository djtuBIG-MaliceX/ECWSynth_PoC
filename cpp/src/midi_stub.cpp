#include "midi_in.h"

namespace ecwcli {

std::vector<MidiInputDevice> listMidiInputDevices()
{
    return {};
}

bool selectMidiInputDevice(const std::string&, MidiInputDevice&, std::string& error)
{
    error = "Live MIDI input is not available in this build";
    return false;
}

std::unique_ptr<MidiInput> openMidiInput(const MidiInputDevice&, std::string& error)
{
    error = "Live MIDI input is not available in this build";
    return nullptr;
}

} // namespace ecwcli
