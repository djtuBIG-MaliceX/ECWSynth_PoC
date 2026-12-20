#include "ecw_synth.h"

#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

namespace {

bool readExact(HANDLE handle, void* data, std::uint32_t size)
{
    auto* cursor = static_cast<std::uint8_t*>(data);
    while (size > 0) {
        DWORD got = 0;
        if (!ReadFile(handle, cursor, size, &got, nullptr) || got == 0)
            return false;
        cursor += got;
        size -= got;
    }
    return true;
}

bool writeAll(HANDLE handle, const void* data, std::uint32_t size)
{
    const auto* cursor = static_cast<const std::uint8_t*>(data);
    while (size > 0) {
        DWORD wrote = 0;
        if (!WriteFile(handle, cursor, size, &wrote, nullptr) || wrote == 0)
            return false;
        cursor += wrote;
        size -= wrote;
    }
    return true;
}

void writeU32(HANDLE handle, std::uint32_t value)
{
    std::uint8_t bytes[4] {
        static_cast<std::uint8_t>(value),
        static_cast<std::uint8_t>(value >> 8),
        static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 24),
    };
    writeAll(handle, bytes, sizeof(bytes));
}

bool readU32(HANDLE handle, std::uint32_t& value)
{
    std::uint8_t bytes[4] {};
    if (!readExact(handle, bytes, sizeof(bytes)))
        return false;
    value = static_cast<std::uint32_t>(bytes[0])
          | static_cast<std::uint32_t>(bytes[1]) << 8
          | static_cast<std::uint32_t>(bytes[2]) << 16
          | static_cast<std::uint32_t>(bytes[3]) << 24;
    return true;
}

bool writeStatus(HANDLE out, bool ok, const std::string& message = {})
{
    const std::uint8_t status = ok ? 0 : 1;
    if (!writeAll(out, &status, 1))
        return false;
    if (!ok) {
        const auto length = static_cast<std::uint32_t>(message.size());
        writeU32(out, length);
        if (length)
            writeAll(out, message.data(), length);
    }
    return true;
}

} // namespace

int main()
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr)
        return 64;
    if (argc < 4) {
        LocalFree(argv);
        return 64;
    }
    const std::wstring kindArg = argv[1];
    const std::wstring driverPath = argv[2];
    const std::wstring ecwPath = argv[3];
    const std::wstring modeArg = argc >= 5 ? argv[4] : L"auto";
    LocalFree(argv);

    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (in == INVALID_HANDLE_VALUE || out == INVALID_HANDLE_VALUE)
        return 65;

    const ecw::DriverKind kind =
        (kindArg == L"wdm" || kindArg == L"WDM") ? ecw::DriverKind::wdm
                                                 : ecw::DriverKind::vxd;
    ecw::EngineMode mode = ecw::EngineMode::automatic;
    if (modeArg == L"native" || modeArg == L"NATIVE")
        mode = ecw::EngineMode::native;
    else if (modeArg == L"decompiled" || modeArg == L"DECOMPILED")
        mode = ecw::EngineMode::decompiled;
    std::unique_ptr<ecw::Synth> synth;
    try {
        synth = std::make_unique<ecw::Synth>(
            kind, std::filesystem::path(driverPath),
            std::filesystem::path(ecwPath), mode);
    } catch (const std::exception& error) {
        writeStatus(out, false, error.what());
        return 1;
    } catch (...) {
        writeStatus(out, false, "unknown native synth construction failure");
        return 1;
    }
    if (!writeStatus(out, true))
        return 0;

    for (;;) {
        std::uint8_t command = 0;
        if (!readExact(in, &command, 1))
            break;
        try {
            switch (command) {
            case 1: {
                std::uint32_t dword = 0;
                if (!readU32(in, dword))
                    return 0;
                synth->sendMidi(dword);
                if (!writeStatus(out, true))
                    return 0;
                break;
            }
            case 2: {
                alignas(16) std::int16_t block[256 * 2] {};
                synth->renderBlock(block);
                const std::uint8_t status = 0;
                if (!writeAll(out, &status, 1)
                    || !writeAll(out, block, sizeof(block)))
                    return 0;
                break;
            }
            case 3: {
                std::uint32_t flags = 0;
                if (!readU32(in, flags))
                    return 0;
                synth->setEffectsFlags(flags);
                if (!writeStatus(out, true))
                    return 0;
                break;
            }
            case 4: {
                const std::uint32_t flags = synth->effectsFlags();
                const std::uint8_t status = 0;
                if (!writeAll(out, &status, 1))
                    return 0;
                writeU32(out, flags);
                break;
            }
            case 5:
                writeStatus(out, true);
                return 0;
            default: {
                writeStatus(out, false, "unknown worker command");
                return 0;
            }
            }
        } catch (const std::exception& error) {
            writeStatus(out, false, error.what());
        } catch (...) {
            writeStatus(out, false, "unknown native synth failure");
        }
    }
    return 0;
}
