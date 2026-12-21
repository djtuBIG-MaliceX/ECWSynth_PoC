#include "platform.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <limits.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace ecwcli {

std::filesystem::path executableDirectory()
{
#if defined(_WIN32)
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr, buffer.data(),
                                               static_cast<DWORD>(buffer.size()));
        if (size == 0)
            break;
        if (size < buffer.size()) {
            buffer.resize(size);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buffer(size, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
            buffer.resize(std::char_traits<char>::length(buffer.c_str()));
            std::error_code ec;
            auto absolute = std::filesystem::weakly_canonical(buffer, ec);
            return (ec ? std::filesystem::path(buffer) : absolute).parent_path();
        }
    }
#else
    std::array<char, PATH_MAX> buffer {};
    const ssize_t size = ::readlink("/proc/self/exe", buffer.data(),
                                    buffer.size() - 1);
    if (size > 0) {
        buffer[static_cast<std::size_t>(size)] = '\0';
        return std::filesystem::path(buffer.data()).parent_path();
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

std::filesystem::path libraryDirectory(const void* address)
{
#if defined(_WIN32)
    if (address != nullptr) {
        HMODULE module = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                    | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(address), &module)
            && module != nullptr) {
            std::wstring buffer(MAX_PATH, L'\0');
            for (;;) {
                const DWORD size = GetModuleFileNameW(
                    module, buffer.data(), static_cast<DWORD>(buffer.size()));
                if (size == 0)
                    break;
                if (size < buffer.size()) {
                    buffer.resize(size);
                    return std::filesystem::path(buffer).parent_path();
                }
                buffer.resize(buffer.size() * 2);
            }
        }
    }
#else
    (void)address;
#endif
    return executableDirectory();
}

std::vector<std::filesystem::path> searchRoots()
{
    return searchRoots(executableDirectory());
}

std::vector<std::filesystem::path> searchRoots(
    const std::filesystem::path& primaryDirectory)
{
    std::vector<std::filesystem::path> roots;
    auto add = [&](const std::filesystem::path& path) {
        if (path.empty())
            return;
        for (const auto& existing : roots) {
            if (existing == path)
                return;
        }
        roots.push_back(path);
    };

    std::filesystem::path directory = primaryDirectory;
    for (int i = 0; i <= 5 && !directory.empty(); ++i) {
        add(directory);
        const auto parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = parent;
    }

    std::error_code ec;
    add(std::filesystem::current_path(ec));
    return roots;
}

std::optional<std::filesystem::path> findRelativeFile(
    const std::filesystem::path& relative)
{
    return findRelativeFile(relative, executableDirectory());
}

std::optional<std::filesystem::path> findRelativeFile(
    const std::filesystem::path& relative,
    const std::filesystem::path& primaryDirectory)
{
    if (relative.is_absolute()) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(relative, ec))
            return relative;
        return std::nullopt;
    }
    for (const auto& root : searchRoots(primaryDirectory)) {
        const auto candidate = root / relative;
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> findNativeWorker()
{
    if (const auto override = getEnvironment("ECWSYNTH_NATIVE_WORKER")) {
        const auto path = stringToPath(*override);
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec))
            return path;
        return std::nullopt;
    }
#if defined(_WIN32)
    const char* name = "ecwsynth-worker.exe";
#else
    const char* name = "ecwsynth-worker.exe";
#endif
    const std::filesystem::path relativeCandidates[] = {
        std::filesystem::path("native") / "bin" / name,
        std::filesystem::path("native") / "build" / name,
        std::filesystem::path("native") / "build" / "Release" / name,
        std::filesystem::path("driver") / name,
        std::filesystem::path(name),
    };
    for (const auto& relative : relativeCandidates) {
        if (const auto found = findRelativeFile(relative))
            return found;
    }
    return std::nullopt;
}

std::string pathToString(const std::filesystem::path& path)
{
#if defined(_WIN32)
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
    return path.string();
#endif
}

std::filesystem::path stringToPath(const std::string& value)
{
#if defined(_WIN32)
    return std::filesystem::path(value);
#else
    return std::filesystem::path(value);
#endif
}

std::optional<std::string> getEnvironment(const char* name)
{
#if defined(_WIN32)
    wchar_t buffer[32768];
    const DWORD size = GetEnvironmentVariableW(
        std::wstring(name, name + std::char_traits<char>::length(name)).c_str(),
        buffer, static_cast<DWORD>(std::size(buffer)));
    if (size == 0 || size >= std::size(buffer))
        return std::nullopt;
    const auto utf8 = std::filesystem::path(std::wstring(buffer, size)).u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#else
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0')
        return std::nullopt;
    return std::string(value);
#endif
}

std::optional<std::string> findExecutableInPath(const std::string& name)
{
    if (name.find('/') != std::string::npos
        || name.find('\\') != std::string::npos) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(name, ec))
            return name;
        return std::nullopt;
    }
    const auto pathEnv = getEnvironment("PATH");
    if (!pathEnv)
        return std::nullopt;
    const char separator = ':';
#if defined(_WIN32)
    const char pathSeparator = ';';
#else
    const char pathSeparator = ':';
#endif
    (void)separator;
    std::size_t start = 0;
    while (start <= pathEnv->size()) {
        const std::size_t end = pathEnv->find(pathSeparator, start);
        const std::string directory = pathEnv->substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (!directory.empty()) {
            const auto candidate = std::filesystem::path(directory)
                / (name + ".exe");
#if defined(_WIN32)
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec))
                return pathToString(candidate);
#else
            (void)candidate;
#endif
        }
        if (!directory.empty()) {
            const auto candidate = std::filesystem::path(directory) / name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec))
                return pathToString(candidate);
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return std::nullopt;
}

std::string winePath(const std::filesystem::path& path)
{
    const auto absolute = std::filesystem::absolute(path);
    const std::string text = pathToString(absolute);
    if (text.size() >= 2 && text[1] == ':')
        return text;
    std::string converted = "Z:";
    for (char ch : text)
        converted.push_back(ch == '/' ? '\\' : ch);
    if (converted.size() <= 2 || converted[2] != '\\')
        converted.insert(2, 1, '\\');
    return converted;
}

void sleepMilliseconds(int milliseconds)
{
    if (milliseconds <= 0)
        return;
#if defined(_WIN32)
    Sleep(static_cast<DWORD>(milliseconds));
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
#endif
}

} // namespace ecwcli
