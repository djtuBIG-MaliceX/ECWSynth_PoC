#include "midi_in.h"

#include <alsa/asoundlib.h>

#include <cctype>
#include <mutex>
#include <string>
#include <vector>

namespace ecwcli {
namespace {

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

struct AlsaSeqHandle {
    snd_seq_t* seq = nullptr;
    ~AlsaSeqHandle()
    {
        if (seq != nullptr)
            snd_seq_close(seq);
    }
};

std::vector<MidiInputDevice> enumeratePorts()
{
    std::vector<MidiInputDevice> devices;
    snd_seq_t* seq = nullptr;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0)
        return devices;
    snd_seq_set_client_name(seq, "ECWSynth CLI");
    snd_seq_client_info_t* clientInfo = nullptr;
    snd_seq_port_info_t* portInfo = nullptr;
    snd_seq_client_info_alloca(&clientInfo);
    snd_seq_port_info_alloca(&portInfo);
    snd_seq_client_info_set_client(clientInfo, -1);
    while (snd_seq_query_next_client(seq, clientInfo) >= 0) {
        const int client = snd_seq_client_info_get_client(clientInfo);
        const char* clientName = snd_seq_client_info_get_name(clientInfo);
        snd_seq_port_info_set_client(portInfo, client);
        snd_seq_port_info_set_port(portInfo, -1);
        while (snd_seq_query_next_port(seq, portInfo) >= 0) {
            const unsigned int caps = snd_seq_port_info_get_capability(portInfo);
            // A usable MIDI source must be readable and accept read
            // subscriptions; the kernel rejects connect_from() on ports
            // without SUBS_READ (e.g. PipeWire seq ports expose READ|WRITE
            // only), so listing them would only produce start() failures.
            if ((caps & SND_SEQ_PORT_CAP_READ) == 0)
                continue;
            if ((caps & SND_SEQ_PORT_CAP_SUBS_READ) == 0)
                continue;
            if ((caps & SND_SEQ_PORT_CAP_NO_EXPORT) != 0)
                continue;
            if ((caps & SND_SEQ_PORT_CAP_INACTIVE) != 0)
                continue;
            const unsigned int type = snd_seq_port_info_get_type(portInfo);
            if ((type & SND_SEQ_PORT_TYPE_MIDI_GENERIC) == 0)
                continue;
            const int port = snd_seq_port_info_get_port(portInfo);
            const char* portName = snd_seq_port_info_get_name(portInfo);
            MidiInputDevice device;
            device.index = static_cast<int>(devices.size());
            device.id = std::to_string(client) + ":" + std::to_string(port);
            device.name = std::string(clientName ? clientName : "client")
                + ":" + std::to_string(port) + " "
                + (portName ? portName : "");
            device.isDefault = devices.empty();
            devices.push_back(std::move(device));
        }
    }
    snd_seq_close(seq);
    return devices;
}

class AlsaMidiInput final : public MidiInput {
public:
    explicit AlsaMidiInput(std::string id)
        : id_(std::move(id))
    {
    }

    ~AlsaMidiInput() override { stop(); }

    bool start(std::string& error) override
    {
        if (seq_ != nullptr)
            return true;
        const auto colon = id_.find(':');
        if (colon == std::string::npos) {
            error = "invalid ALSA MIDI device identifier";
            return false;
        }
        int client = 0;
        int port = 0;
        try {
            client = std::stoi(id_.substr(0, colon));
            port = std::stoi(id_.substr(colon + 1));
        } catch (...) {
            error = "invalid ALSA MIDI device identifier";
            return false;
        }
        if (snd_seq_open(&seq_, "default", SND_SEQ_OPEN_INPUT, 0) < 0) {
            seq_ = nullptr;
            error = "cannot open ALSA sequencer (is /dev/snd/seq available?)";
            return false;
        }
        snd_seq_set_client_name(seq_, "ECWSynth CLI");
        const int ourPort = snd_seq_create_simple_port(
            seq_, "ECW In",
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_MIDI_GENERIC);
        if (ourPort < 0) {
            error = "cannot create ALSA sequencer port";
            stop();
            return false;
        }
        if (snd_seq_connect_from(seq_, ourPort, client, port) < 0) {
            error = "cannot connect ALSA MIDI source " + id_;
            stop();
            return false;
        }
        snd_seq_nonblock(seq_, 1);
        return true;
    }

    void stop() override
    {
        if (seq_ != nullptr) {
            snd_seq_close(seq_);
            seq_ = nullptr;
        }
    }

    void drain(std::vector<MidiInputMessage>& out) override
    {
        if (seq_ == nullptr)
            return;
        snd_seq_event_t* event = nullptr;
        while (snd_seq_event_input(seq_, &event) >= 0 && event != nullptr) {
            if (event->type == SND_SEQ_EVENT_SYSEX) {
                MidiInputMessage message;
                message.isSysex = true;
                const auto* data = static_cast<const std::uint8_t*>(
                    event->data.ext.ptr);
                if (data != nullptr && event->data.ext.len > 0) {
                    message.sysex.assign(data, data + event->data.ext.len);
                    if (message.sysex.front() != 0xF0)
                        message.sysex.insert(message.sysex.begin(), 0xF0);
                    if (message.sysex.back() != 0xF7)
                        message.sysex.push_back(0xF7);
                    out.push_back(std::move(message));
                }
                snd_seq_free_event(event);
                continue;
            }
            if (snd_seq_ev_is_channel_type(event)) {
                const int channel = event->data.control.channel;
                const int type = event->type;
                std::uint8_t status = 0;
                std::uint8_t d1 = 0;
                std::uint8_t d2 = 0;
                switch (type) {
                case SND_SEQ_EVENT_NOTEON:
                    status = 0x90;
                    d1 = event->data.note.note;
                    d2 = event->data.note.velocity;
                    break;
                case SND_SEQ_EVENT_NOTEOFF:
                    status = 0x80;
                    d1 = event->data.note.note;
                    d2 = event->data.note.velocity;
                    break;
                case SND_SEQ_EVENT_KEYPRESS:
                    status = 0xA0;
                    d1 = event->data.note.note;
                    d2 = event->data.note.velocity;
                    break;
                case SND_SEQ_EVENT_CONTROLLER:
                    status = 0xB0;
                    d1 = event->data.control.param;
                    d2 = event->data.control.value;
                    break;
                case SND_SEQ_EVENT_PGMCHANGE:
                    status = 0xC0;
                    d1 = event->data.control.value;
                    break;
                case SND_SEQ_EVENT_CHANPRESS:
                    status = 0xD0;
                    d1 = event->data.control.value;
                    break;
                case SND_SEQ_EVENT_PITCHBEND: {
                    status = 0xE0;
                    // ALSA exposes 14-bit pitch bend as 0..16383.
                    const int value = event->data.control.value;
                    d1 = static_cast<std::uint8_t>(value & 0x7F);
                    d2 = static_cast<std::uint8_t>((value >> 7) & 0x7F);
                    break;
                }
                default:
                    snd_seq_free_event(event);
                    continue;
                }
                if (status != 0) {
                    MidiInputMessage message;
                    message.isSysex = false;
                    message.dword = static_cast<std::uint32_t>(status | channel)
                        | (static_cast<std::uint32_t>(d1) << 8)
                        | (static_cast<std::uint32_t>(d2) << 16);
                    out.push_back(std::move(message));
                }
            }
            snd_seq_free_event(event);
        }
    }

private:
    std::string id_;
    snd_seq_t* seq_ = nullptr;
};

} // namespace

std::vector<MidiInputDevice> listMidiInputDevices()
{
    return enumeratePorts();
}

bool selectMidiInputDevice(const std::string& spec, MidiInputDevice& out,
                           std::string& error)
{
    const auto devices = listMidiInputDevices();
    if (devices.empty()) {
        error = "No MIDI input devices found via ALSA sequencer";
        return false;
    }
    std::string text = spec;
    const auto first = text.find_first_not_of(" \t\r\n");
    const auto last = text.find_last_not_of(" \t\r\n");
    if (first == std::string::npos)
        text = "0";
    else
        text = text.substr(first, last - first + 1);
    bool digits = !text.empty();
    for (char ch : text) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            digits = false;
            break;
        }
    }
    if (digits) {
        const int index = std::stoi(text);
        for (const auto& device : devices) {
            if (device.index == index) {
                out = device;
                return true;
            }
        }
        error = "MIDI input index " + std::to_string(index)
            + " out of range; use --list-devices";
        return false;
    }
    const std::string needle = toLower(text);
    for (const auto& device : devices) {
        if (toLower(device.name).find(needle) != std::string::npos) {
            out = device;
            return true;
        }
    }
    error = "No MIDI input matches '" + text + "'; use --list-devices";
    return false;
}

std::unique_ptr<MidiInput> openMidiInput(const MidiInputDevice& device,
                                         std::string&)
{
    return std::make_unique<AlsaMidiInput>(device.id);
}

} // namespace ecwcli
