#include "midi_in.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace ecwcli {
namespace {

std::string cfStringToUtf8(CFStringRef text)
{
    if (!text)
        return {};
    const CFIndex length = CFStringGetLength(text);
    const CFIndex maxBytes = CFStringGetMaximumSizeForEncoding(
        length, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(std::max<CFIndex>(maxBytes, 1)), '\0');
    if (CFStringGetCString(text, out.data(), maxBytes, kCFStringEncodingUTF8))
        out.resize(std::strlen(out.c_str()));
    else
        out.clear();
    return out;
}

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

std::string endpointName(MIDIEndpointRef endpoint)
{
    CFStringRef name = nullptr;
    if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name) == noErr
        && name != nullptr) {
        const std::string text = cfStringToUtf8(name);
        CFRelease(name);
        return text;
    }
    return "MIDI Input";
}

class CoreMidiInput final : public MidiInput {
public:
    explicit CoreMidiInput(int endpointIndex)
        : endpointIndex_(endpointIndex)
    {
    }

    ~CoreMidiInput() override { stop(); }

    bool start(std::string& error) override
    {
        if (client_ != nullptr)
            return true;
        if (MIDIClientCreate(CFSTR("ECWSynth"), nullptr, nullptr, &client_) != noErr) {
            error = "MIDIClientCreate failed";
            client_ = nullptr;
            return false;
        }
        const ItemCount sourceCount = MIDIGetNumberOfSources();
        if (endpointIndex_ < 0
            || static_cast<ItemCount>(endpointIndex_) >= sourceCount) {
            error = "MIDI source endpoint is no longer available";
            stop();
            return false;
        }
        const MIDIEndpointRef source = MIDIGetSource(
            static_cast<ItemCount>(endpointIndex_));
        if (MIDIInputPortCreate(client_, CFSTR("ECWSynth In"),
                                &CoreMidiInput::readProc, this, &port_) != noErr) {
            error = "MIDIInputPortCreate failed";
            stop();
            return false;
        }
        if (MIDIPortConnectSource(port_, source, nullptr) != noErr) {
            error = "MIDIPortConnectSource failed";
            stop();
            return false;
        }
        return true;
    }

    void stop() override
    {
        if (port_ != nullptr) {
            MIDIPortDispose(port_);
            port_ = nullptr;
        }
        if (client_ != nullptr) {
            MIDIClientDispose(client_);
            client_ = nullptr;
        }
        sysexActive_ = false;
        sysexBuffer_.clear();
        runningStatus_ = 0;
        dataCount_ = 0;
    }

    void drain(std::vector<MidiInputMessage>& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        out.insert(out.end(), queue_.begin(), queue_.end());
        queue_.clear();
    }

private:
    static int expectedLength(std::uint8_t status)
    {
        const std::uint8_t high = status & 0xF0;
        if (high == 0xC0 || high == 0xD0)
            return 1;
        if (high >= 0x80 && high <= 0xE0)
            return 2;
        return 0;
    }

    void consumeByte(std::uint8_t byte)
    {
        if (sysexActive_) {
            sysexBuffer_.push_back(byte);
            if (byte == 0xF7) {
                MidiInputMessage message;
                message.isSysex = true;
                message.sysex = std::move(sysexBuffer_);
                queue_.push_back(std::move(message));
                sysexBuffer_.clear();
                sysexActive_ = false;
            }
            return;
        }
        if (byte >= 0xF8)
            return;
        if (byte == 0xF0) {
            sysexActive_ = true;
            sysexBuffer_.clear();
            sysexBuffer_.push_back(0xF0);
            runningStatus_ = 0;
            dataCount_ = 0;
            return;
        }
        if (byte >= 0xF1) {
            runningStatus_ = 0;
            dataCount_ = 0;
            return;
        }
        if (byte >= 0x80) {
            runningStatus_ = byte;
            dataCount_ = 0;
            return;
        }
        if (runningStatus_ == 0)
            return;
        const int needed = expectedLength(runningStatus_);
        if (needed <= 0)
            return;
        data_[dataCount_++] = byte;
        if (dataCount_ < needed)
            return;
        MidiInputMessage message;
        message.isSysex = false;
        message.dword = static_cast<std::uint32_t>(runningStatus_)
            | (static_cast<std::uint32_t>(data_[0]) << 8)
            | (static_cast<std::uint32_t>(needed >= 2 ? data_[1] : 0) << 16);
        queue_.push_back(std::move(message));
        dataCount_ = 0;
    }

    static void readProc(const MIDIPacketList* packetList, void* readProcRefCon,
                         void*)
    {
        auto* self = static_cast<CoreMidiInput*>(readProcRefCon);
        if (self == nullptr || packetList == nullptr)
            return;
        std::lock_guard<std::mutex> lock(self->mutex_);
        const MIDIPacket* packet = &packetList->packet[0];
        for (UInt32 i = 0; i < packetList->numPackets; ++i) {
            for (UInt16 b = 0; b < packet->length; ++b)
                self->consumeByte(packet->data[b]);
            packet = MIDIPacketNext(packet);
        }
    }

    int endpointIndex_ = 0;
    MIDIClientRef client_ = nullptr;
    MIDIPortRef port_ = nullptr;
    std::mutex mutex_;
    std::vector<MidiInputMessage> queue_;
    bool sysexActive_ = false;
    std::vector<std::uint8_t> sysexBuffer_;
    std::uint8_t runningStatus_ = 0;
    std::uint8_t data_[2] {};
    int dataCount_ = 0;
};

} // namespace

std::vector<MidiInputDevice> listMidiInputDevices()
{
    std::vector<MidiInputDevice> devices;
    MIDIClientRef client = nullptr;
    if (MIDIClientCreate(CFSTR("ECWSynth"), nullptr, nullptr, &client) != noErr)
        return devices;
    const ItemCount count = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < count; ++i) {
        MidiInputDevice device;
        device.index = static_cast<int>(i);
        device.id = std::to_string(static_cast<unsigned long>(i));
        device.name = endpointName(MIDIGetSource(i));
        device.isDefault = (i == 0);
        devices.push_back(std::move(device));
    }
    MIDIClientDispose(client);
    return devices;
}

bool selectMidiInputDevice(const std::string& spec, MidiInputDevice& out,
                           std::string& error)
{
    const auto devices = listMidiInputDevices();
    if (devices.empty()) {
        error = "No MIDI input devices found";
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
    return std::make_unique<CoreMidiInput>(std::stoi(device.id));
}

} // namespace ecwcli
