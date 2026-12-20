#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ecwcli {

// Directory containing the running executable (or current directory if unknown).
std::filesystem::path executableDirectory();

// Directory of the module containing `address` (the DLL for VST2, the running
// executable for the CLI). Falls back to executableDirectory() if unknown.
std::filesystem::path libraryDirectory(const void* address);

// Search roots: primary directory and its ancestors first, then the current
// working directory as a fallback.
std::vector<std::filesystem::path> searchRoots();
std::vector<std::filesystem::path> searchRoots(
    const std::filesystem::path& primaryDirectory);

std::optional<std::filesystem::path> findRelativeFile(
    const std::filesystem::path& relative);
std::optional<std::filesystem::path> findRelativeFile(
    const std::filesystem::path& relative,
    const std::filesystem::path& primaryDirectory);

// Locate native/bin/ecwsynth-worker.exe (or the ECWSYNTH_NATIVE_WORKER path).
std::optional<std::filesystem::path> findNativeWorker();

std::string pathToString(const std::filesystem::path& path);
std::filesystem::path stringToPath(const std::string& value);

std::optional<std::string> getEnvironment(const char* name);
std::optional<std::string> findExecutableInPath(const std::string& name);

// Convert a POSIX path to the Windows path Wine should receive.
std::string winePath(const std::filesystem::path& path);

void sleepMilliseconds(int milliseconds);

} // namespace ecwcli
