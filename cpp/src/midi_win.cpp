#include "midi_in.h"

#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

namespace ecwcli {
namespace {

std::string narrowWide(const wchar_t* text)
{
    if (text == nullptr)
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0,
                                           nullptr, nullptr);
    if (needed <= 1)
        return {};
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string toLower(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return text;
}

class WinMidiInput final : public MidiInput {
public:
    explicit WinMidiInput(std::string id)
        : id_(std::move(id))
    {
        for (auto& buffer : buffers_)
            buffer.assign(4096, 0);
    }

    ~WinMidiInput() override { stop(); }

    bool start(std::string& error) override
    {
        if (handle_ != nullptr)
            return true;
        const UINT deviceId = static_cast<UINT>(std::stoul(id_));
        const MMRESULT openResult = midiInOpen(
            &handle_, deviceId, reinterpret_cast<DWORD_PTR>(&WinMidiInput::callback),
            reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION);
        if (openResult != MMSYSERR_NOERROR) {
            handle_ = nullptr;
            error = "midiInOpen failed for device " + id_;
            return false;
        }
        for (std::size_t i = 0; i < headers_.size(); ++i) {
            headers_[i] = {};
            headers_[i].lpData = reinterpret_cast<LPSTR>(buffers_[i].data());
            headers_[i].dwBufferLength =
                static_cast<DWORD>(buffers_[i].size());
            const MMRESULT prepare = midiInPrepareHeader(
                handle_, &headers_[i], sizeof(MIDIHDR));
            if (prepare != MMSYSERR_NOERROR) {
                error = "midiInPrepareHeader failed";
                stop();
                return false;
            }
            midiInAddBuffer(handle_, &headers_[i], sizeof(MIDIHDR));
        }
        if (midiInStart(handle_) != MMSYSERR_NOERROR) {
            error = "midiInStart failed";
            stop();
            return false;
        }
        return true;
    }

    void stop() override
    {
        if (handle_ == nullptr)
            return;
        midiInStop(handle_);
        midiInReset(handle_);
        for (auto& header : headers_) {
            midiInUnprepareHeader(handle_, &header, sizeof(MIDIHDR));
        }
        midiInClose(handle_);
        handle_ = nullptr;
    }

    void drain(std::vector<MidiInputMessage>& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        out.insert(out.end(), queue_.begin(), queue_.end());
        queue_.clear();
    }

private:
    static void CALLBACK callback(HMIDIIN, UINT message, DWORD_PTR instance,
                                  DWORD_PTR param1, DWORD_PTR)
    {
        auto* self = reinterpret_cast<WinMidiInput*>(instance);
        if (self == nullptr)
            return;
        if (message == MIM_DATA) {
            MidiInputMessage item;
            item.isSysex = false;
            item.dword = static_cast<std::uint32_t>(param1);
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->queue_.push_back(std::move(item));
        } else if (message == MIM_LONGDATA) {
            auto* header = reinterpret_cast<MIDIHDR*>(param1);
            if (header != nullptr && header->dwBytesRecorded > 0) {
                MidiInputMessage item;
                item.isSysex = true;
                const auto* data = reinterpret_cast<const std::uint8_t*>(
                    header->lpData);
                item.sysex.assign(data, data + header->dwBytesRecorded);
                {
                    std::lock_guard<std::mutex> lock(self->mutex_);
                    self->queue_.push_back(std::move(item));
                }
            }
            if (self->handle_ != nullptr) {
                header->dwBytesRecorded = 0;
                header->dwFlags = 0;
                midiInAddBuffer(self->handle_, header, sizeof(MIDIHDR));
            }
        }
    }

    std::string id_;
    HMIDIIN handle_ = nullptr;
    std::vector<std::vector<std::uint8_t>> buffers_{ 8 };
    std::vector<MIDIHDR> headers_{ 8 };
    std::mutex mutex_;
    std::vector<MidiInputMessage> queue_;
};

} // namespace

std::vector<MidiInputDevice> listMidiInputDevices()
{
    std::vector<MidiInputDevice> devices;
    const UINT count = midiInGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        MIDIINCAPSW caps {};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR)
            continue;
        MidiInputDevice device;
        device.index = static_cast<int>(devices.size());
        device.id = std::to_string(i);
        device.name = narrowWide(caps.szPname);
        device.isDefault = devices.empty();
        devices.push_back(std::move(device));
    }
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
    return std::make_unique<WinMidiInput>(device.id);
}

} // namespace ecwcli
