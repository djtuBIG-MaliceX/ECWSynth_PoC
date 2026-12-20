#include "smf.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ecwcli {
namespace {

class Reader {
public:
    explicit Reader(std::vector<std::uint8_t> bytes)
        : bytes_(std::move(bytes))
    {
    }

    std::size_t remaining() const { return bytes_.size() - position_; }
    bool empty() const { return position_ >= bytes_.size(); }

    std::uint8_t u8()
    {
        if (position_ >= bytes_.size())
            throw std::runtime_error("unexpected end of MIDI file");
        return bytes_[position_++];
    }

    std::uint16_t be16()
    {
        const std::uint16_t hi = u8();
        const std::uint16_t lo = u8();
        return static_cast<std::uint16_t>((hi << 8) | lo);
    }

    std::uint32_t be32()
    {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i)
            value = (value << 8) | u8();
        return value;
    }

    std::uint32_t vlq()
    {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const std::uint8_t byte = u8();
            value = (value << 7) | (byte & 0x7F);
            if ((byte & 0x80) == 0)
                return value;
        }
        throw std::runtime_error("invalid MIDI variable-length quantity");
    }

    void readExact(void* dest, std::size_t count)
    {
        if (count > remaining())
            throw std::runtime_error("unexpected end of MIDI file");
        std::copy_n(bytes_.data() + position_, count,
                    static_cast<std::uint8_t*>(dest));
        position_ += count;
    }

    std::vector<std::uint8_t> readBytes(std::size_t count)
    {
        if (count > remaining())
            throw std::runtime_error("unexpected end of MIDI file");
        std::vector<std::uint8_t> out(
            bytes_.begin() + static_cast<std::ptrdiff_t>(position_),
            bytes_.begin() + static_cast<std::ptrdiff_t>(position_ + count));
        position_ += count;
        return out;
    }

    std::string tag()
    {
        char buffer[4] {};
        readExact(buffer, 4);
        return std::string(buffer, 4);
    }

private:
    std::vector<std::uint8_t> bytes_;
    std::size_t position_ = 0;
};

enum class RawKind {
    Channel,
    Tempo,
    Sysex,
    Other,
};

struct RawEvent {
    std::uint64_t tick = 0;
    std::size_t order = 0;
    RawKind kind = RawKind::Other;
    std::uint32_t dword = 0;
    std::vector<std::uint8_t> sysex;
    std::uint32_t tempo = 0;
};

std::vector<std::uint8_t> readFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("cannot open MIDI file: " + path.string());
    const auto size = input.tellg();
    if (size < 0)
        throw std::runtime_error("cannot read MIDI file: " + path.string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!bytes.empty()) {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!input)
            throw std::runtime_error("cannot read MIDI file: " + path.string());
    }
    return bytes;
}

void parseTrack(Reader& reader, std::size_t trackIndex,
                std::vector<RawEvent>& raw, std::size_t& orderCounter,
                int& skipped)
{
    std::uint64_t tick = 0;
    std::uint8_t runningStatus = 0;
    std::size_t eventIndex = 0;
    (void)trackIndex;
    while (!reader.empty()) {
        const std::uint32_t delta = reader.vlq();
        tick += delta;
        if (reader.empty())
            throw std::runtime_error("truncated MIDI track event");
        std::uint8_t status = reader.u8();
        const std::size_t eventOrder = orderCounter++;

        if (status < 0x80) {
            if (runningStatus == 0)
                throw std::runtime_error("MIDI running status without a status byte");
            // Put the byte back by treating it as data1 without consuming again.
            const std::uint8_t firstData = status;
            status = runningStatus;
            if (status >= 0x80 && status < 0xF0) {
                const std::uint8_t high = status & 0xF0;
                const std::uint8_t data2 = (high == 0xC0 || high == 0xD0)
                    ? 0 : reader.u8();
                raw.push_back(RawEvent {
                    tick, eventOrder, RawKind::Channel,
                    static_cast<std::uint32_t>(status)
                        | (static_cast<std::uint32_t>(firstData) << 8)
                        | (static_cast<std::uint32_t>(data2) << 16),
                    {}, 0 });
            } else {
                ++skipped;
            }
            ++eventIndex;
            continue;
        }

        if (status >= 0x80 && status < 0xF0) {
            runningStatus = status;
            const std::uint8_t high = status & 0xF0;
            const std::uint8_t data1 = reader.u8();
            const std::uint8_t data2 = (high == 0xC0 || high == 0xD0)
                ? 0 : reader.u8();
            raw.push_back(RawEvent {
                tick, eventOrder, RawKind::Channel,
                static_cast<std::uint32_t>(status)
                    | (static_cast<std::uint32_t>(data1) << 8)
                    | (static_cast<std::uint32_t>(data2) << 16),
                {}, 0 });
            ++eventIndex;
            continue;
        }

        runningStatus = 0;
        if (status == 0xFF) {
            const std::uint8_t metaType = reader.u8();
            const std::uint32_t length = reader.vlq();
            const auto data = reader.readBytes(length);
            if (metaType == 0x51 && length == 3) {
                const std::uint32_t tempo = (static_cast<std::uint32_t>(data[0]) << 16)
                    | (static_cast<std::uint32_t>(data[1]) << 8)
                    | static_cast<std::uint32_t>(data[2]);
                raw.push_back(RawEvent { tick, eventOrder, RawKind::Tempo, 0, {}, tempo });
            } else {
                raw.push_back(RawEvent { tick, eventOrder, RawKind::Other, 0, {}, 0 });
            }
            ++eventIndex;
            continue;
        }
        if (status == 0xF0 || status == 0xF7) {
            const std::uint32_t length = reader.vlq();
            auto data = reader.readBytes(length);
            if (status == 0xF0) {
                std::vector<std::uint8_t> sysex;
                sysex.push_back(0xF0);
                if (!data.empty() && data.front() == 0xF0)
                    data.erase(data.begin());
                if (!data.empty() && data.back() == 0xF7)
                    data.pop_back();
                sysex.insert(sysex.end(), data.begin(), data.end());
                sysex.push_back(0xF7);
                raw.push_back(RawEvent { tick, eventOrder, RawKind::Sysex, 0,
                                         std::move(sysex), 0 });
            } else if (!data.empty() && data.front() == 0xF0) {
                raw.push_back(RawEvent { tick, eventOrder, RawKind::Sysex, 0,
                                         std::move(data), 0 });
            } else {
                ++skipped;
            }
            ++eventIndex;
            continue;
        }
        if (status >= 0xF1 && status <= 0xF6) {
            int dataBytes = 0;
            if (status == 0xF2)
                dataBytes = 2;
            else if (status != 0xF4 && status != 0xF5 && status != 0xF6)
                dataBytes = 1;
            for (int i = 0; i < dataBytes; ++i)
                reader.u8();
            ++skipped;
            ++eventIndex;
            continue;
        }
        ++skipped;
        ++eventIndex;
    }
}

} // namespace

MidiFileData loadMidiFile(const std::filesystem::path& path)
{
    Reader reader(readFile(path));
    if (reader.tag() != "MThd")
        throw std::runtime_error("not a Standard MIDI File (missing MThd)");
    const std::uint32_t headerLength = reader.be32();
    if (headerLength < 6)
        throw std::runtime_error("invalid MIDI header length");
    const std::uint16_t format = reader.be16();
    (void)format;
    const std::uint16_t trackCount = reader.be16();
    const std::uint16_t division = reader.be16();
    if ((division & 0x8000u) != 0)
        throw std::runtime_error("SMPTE MIDI time division is not supported");
    const double ticksPerBeat = static_cast<double>(std::max<std::uint16_t>(1, division));
    if (headerLength > 6)
        reader.readBytes(headerLength - 6);

    std::vector<RawEvent> raw;
    int skipped = 0;
    std::size_t orderCounter = 0;
    for (std::uint16_t i = 0; i < trackCount && !reader.empty(); ++i) {
        const std::string chunkTag = reader.tag();
        const std::uint32_t chunkLength = reader.be32();
        if (chunkLength > reader.remaining()) {
            throw std::runtime_error("truncated MIDI track chunk");
        }
        // Read exactly one chunk into a nested reader.
        const auto chunkData = reader.readBytes(chunkLength);
        if (chunkTag == "MTrk") {
            Reader trackReader { std::vector<std::uint8_t>(chunkData) };
            parseTrack(trackReader, i, raw, orderCounter, skipped);
        }
    }
    if (raw.empty())
        throw std::runtime_error("MIDI file contains no events");

    std::stable_sort(raw.begin(), raw.end(),
                     [](const RawEvent& a, const RawEvent& b) {
                         return a.tick < b.tick;
                     });

    std::uint32_t tempo = 500000;
    std::uint64_t previousTick = 0;
    double elapsed = 0.0;
    std::vector<MidiFileEvent> events;
    for (const auto& item : raw) {
        const std::uint64_t delta = item.tick >= previousTick
            ? item.tick - previousTick : 0;
        previousTick = item.tick;
        elapsed += static_cast<double>(delta) * static_cast<double>(tempo)
            / (1000000.0 * ticksPerBeat);
        if (item.kind == RawKind::Tempo) {
            tempo = item.tempo;
            continue;
        }
        if (item.kind == RawKind::Channel) {
            MidiFileEvent ev;
            ev.frame = static_cast<long long>(
                std::llrint(elapsed * 22050.0));
            ev.isSysex = false;
            ev.dword = item.dword;
            events.push_back(std::move(ev));
        } else if (item.kind == RawKind::Sysex) {
            MidiFileEvent ev;
            ev.frame = static_cast<long long>(
                std::llrint(elapsed * 22050.0));
            ev.isSysex = true;
            ev.sysex = item.sysex;
            events.push_back(std::move(ev));
        }
    }
    std::stable_sort(events.begin(), events.end(),
                     [](const MidiFileEvent& a, const MidiFileEvent& b) {
                         return a.frame < b.frame;
                     });

    MidiFileData data;
    data.events = std::move(events);
    data.skipped = skipped;
    data.timelineSeconds = elapsed;
    return data;
}

} // namespace ecwcli
