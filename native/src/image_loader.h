#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ecw {

struct PeImport {
    std::string dll;
    std::string name;
    std::uint32_t iatRva = 0;
};

struct PeImage {
    std::uint32_t imageBase = 0;
    std::vector<std::uint8_t> image;
    std::vector<PeImport> imports;
};

// Load an LE (VxD) image and apply all fixups for loadBase. The returned
// vector is laid out so byte zero is mapped at loadBase.
std::vector<std::uint8_t> loadLeImage(const std::filesystem::path& path,
                                      std::uint32_t loadBase);

// Load a 32-bit PE image whose preferred image base equals loadBase.
PeImage loadPeImage(const std::filesystem::path& path,
                    std::uint32_t loadBase);

} // namespace ecw
