#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ecwcli {

// Directory containing the running executable (or current directory if unknown).
std::filesystem::path executableDirectory();

// Search roots: current directory, executable directory, and its ancestors.
std::vector<std::filesystem::path> searchRoots();

std::optional<std::filesystem::path> findRelativeFile(
    const std::filesystem::path& relative);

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
