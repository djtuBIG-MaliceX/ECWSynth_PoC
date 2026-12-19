#include "image_loader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace ecw {
namespace {

std::vector<std::uint8_t> readFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("cannot open " + path.string());
    const auto size = input.tellg();
    if (size <= 0)
        throw std::runtime_error("cannot size " + path.string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!input)
        throw std::runtime_error("cannot read " + path.string());
    return bytes;
}

void requireRange(const std::vector<std::uint8_t>& data, std::size_t off,
                  std::size_t size)
{
    if (off > data.size() || size > data.size() - off)
        throw std::runtime_error("truncated driver image");
}

std::uint16_t read16(const std::vector<std::uint8_t>& data, std::size_t off)
{
    requireRange(data, off, 2);
    return static_cast<std::uint16_t>(data[off])
         | static_cast<std::uint16_t>(data[off + 1]) << 8;
}

std::uint32_t read32(const std::vector<std::uint8_t>& data, std::size_t off)
{
    requireRange(data, off, 4);
    return static_cast<std::uint32_t>(data[off])
         | static_cast<std::uint32_t>(data[off + 1]) << 8
         | static_cast<std::uint32_t>(data[off + 2]) << 16
         | static_cast<std::uint32_t>(data[off + 3]) << 24;
}

std::int16_t readS16(const std::vector<std::uint8_t>& data, std::size_t off)
{
    return static_cast<std::int16_t>(read16(data, off));
}

std::string readCString(const std::vector<std::uint8_t>& data, std::size_t off)
{
    requireRange(data, off, 1);
    std::string out;
    while (off < data.size() && data[off] != 0)
        out.push_back(static_cast<char>(data[off++]));
    return out;
}

std::size_t alignUp(std::size_t value, std::size_t alignment)
{
    if (value > std::numeric_limits<std::size_t>::max() - (alignment - 1))
        throw std::runtime_error("image layout overflow");
    return (value + alignment - 1) & ~(alignment - 1);
}

struct LeObject {
    std::uint32_t size = 0;
    std::uint32_t declaredBase = 0;
    std::uint32_t flags = 0;
    std::uint32_t firstPage = 0;
    std::uint32_t pageCount = 0;
    std::size_t imageOffset = 0;
};

std::uint32_t readPageNumber(const std::vector<std::uint8_t>& data,
                             std::size_t off)
{
    requireRange(data, off, 4);
    return static_cast<std::uint32_t>(data[off]) << 16
         | static_cast<std::uint32_t>(data[off + 1]) << 8
         | static_cast<std::uint32_t>(data[off + 2]);
}

void writePartial32(std::vector<std::uint8_t>& image, std::size_t pageOffset,
                    std::uint32_t pageCapacity, std::int16_t sourceOffset,
                    std::uint32_t value)
{
    for (std::size_t byte = 0; byte < 4; ++byte) {
        const auto within = static_cast<std::int32_t>(sourceOffset)
                          + static_cast<std::int32_t>(byte);
        if (within < 0 || within >= static_cast<std::int32_t>(pageCapacity))
            continue;
        const auto dest = pageOffset + static_cast<std::size_t>(within);
        if (dest >= image.size())
            throw std::runtime_error("LE fixup outside object image");
        image[dest] = static_cast<std::uint8_t>(value >> (byte * 8));
    }
}

} // namespace

std::vector<std::uint8_t> loadLeImage(const std::filesystem::path& path,
                                      std::uint32_t loadBase)
{
    const auto file = readFile(path);
    const auto header = static_cast<std::size_t>(read32(file, 0x3C));
    requireRange(file, header, 0x98);
    if (file[header] != 'L' || file[header + 1] != 'E'
        || file[header + 2] != 0 || file[header + 3] != 0)
        throw std::runtime_error("unsupported executable: expected LE image");

    const auto pageCount = read32(file, header + 0x14);
    const auto pageSize = read32(file, header + 0x28);
    const auto lastPageSize = read32(file, header + 0x2C);
    const auto objectCount = read32(file, header + 0x44);
    const auto objectTable = header + read32(file, header + 0x40);
    const auto pageTable = header + read32(file, header + 0x48);
    const auto dataPages = static_cast<std::size_t>(read32(file, header + 0x80));
    const auto fixupPageTable = header + read32(file, header + 0x68);
    const auto fixupRecords = header + read32(file, header + 0x6C);
    if (pageCount == 0 || pageSize == 0 || objectCount == 0
        || lastPageSize > pageSize)
        throw std::runtime_error("invalid LE page layout");

    requireRange(file, objectTable, static_cast<std::size_t>(objectCount) * 24);
    std::vector<LeObject> objects(objectCount);
    std::size_t nextOffset = 0;
    for (std::uint32_t i = 0; i < objectCount; ++i) {
        const auto rec = objectTable + static_cast<std::size_t>(i) * 24;
        auto& obj = objects[i];
        obj.size = read32(file, rec);
        obj.declaredBase = read32(file, rec + 4);
        obj.flags = read32(file, rec + 8);
        obj.firstPage = read32(file, rec + 12);
        obj.pageCount = read32(file, rec + 16);
        obj.imageOffset = i == 0 ? 0 : alignUp(nextOffset, 0x100000);
        if (obj.size == 0 || obj.firstPage == 0 || obj.pageCount == 0)
            throw std::runtime_error("invalid LE object");
        nextOffset = obj.imageOffset + obj.size;
    }

    std::vector<std::uint8_t> image(nextOffset);
    std::vector<std::size_t> pageDest(pageCount);
    std::vector<std::uint32_t> pageCap(pageCount);
    for (const auto& obj : objects) {
        for (std::uint32_t p = 0; p < obj.pageCount; ++p) {
            const auto page = obj.firstPage - 1 + p;
            if (page >= pageCount)
                throw std::runtime_error("LE page index outside table");
            const auto dest = obj.imageOffset + static_cast<std::size_t>(p) * pageSize;
            const auto remainingObj = obj.size > p * pageSize
                ? obj.size - p * pageSize : 0u;
            const auto cap = std::min(pageSize, remainingObj);
            pageDest[page] = dest;
            pageCap[page] = cap;
            const auto physical = readPageNumber(file, pageTable + page * 4);
            if (physical == 0)
                continue;
            const auto moduleBytes = page + 1 == pageCount ? lastPageSize : pageSize;
            const auto bytesOnPage = std::min(cap, moduleBytes);
            const auto src = dataPages + static_cast<std::size_t>(physical - 1) * pageSize;
            requireRange(file, src, bytesOnPage);
            if (dest > image.size() || bytesOnPage > image.size() - dest)
                throw std::runtime_error("LE page outside image");
            std::copy_n(file.begin() + src, bytesOnPage, image.begin() + dest);
        }
    }

    requireRange(file, fixupPageTable, static_cast<std::size_t>(pageCount + 1) * 4);
    for (std::uint32_t page = 0; page < pageCount; ++page) {
        auto rec = fixupRecords + read32(file, fixupPageTable + page * 4);
        const auto end = fixupRecords
            + read32(file, fixupPageTable + (page + 1) * 4);
        if (rec > end || end > file.size())
            throw std::runtime_error("invalid LE fixup range");
        while (rec < end) {
            requireRange(file, rec, 2);
            const auto sourceType = file[rec];
            const auto targetFlags = file[rec + 1];
            rec += 2;
            const auto sourceKind = sourceType & 0x0F;
            const auto targetKind = targetFlags & 0x03;
            if ((sourceKind != 7 && sourceKind != 8) || targetKind != 0)
                throw std::runtime_error("unsupported LE fixup kind");
            std::vector<std::int16_t> sourceOffsets;
            const bool listFlag = (sourceType & 0x20) != 0;
            std::uint32_t count = 1;
            if (listFlag) {
                requireRange(file, rec, 1);
                count = file[rec++];
            } else {
                sourceOffsets.push_back(readS16(file, rec));
                rec += 2;
            }
            std::uint32_t objectNum = 0;
            if (targetFlags & 0x40) {
                requireRange(file, rec, 2);
                objectNum = read16(file, rec);
                rec += 2;
            } else {
                requireRange(file, rec, 1);
                objectNum = file[rec++];
            }
            std::uint32_t target = 0;
            if (targetFlags & 0x10) {
                target = read32(file, rec);
                rec += 4;
            } else {
                target = read16(file, rec);
                rec += 2;
            }
            if (targetFlags & 0x04) {
                if (targetFlags & 0x20) {
                    target += read32(file, rec);
                    rec += 4;
                } else {
                    target += read16(file, rec);
                    rec += 2;
                }
            }
            if (listFlag) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    sourceOffsets.push_back(readS16(file, rec));
                    rec += 2;
                }
            }
            if (objectNum == 0 || objectNum > objects.size())
                throw std::runtime_error("bad LE fixup object");
            const auto& targetObj = objects[objectNum - 1];
            const auto targetAddr = loadBase + targetObj.imageOffset
                                  + targetObj.declaredBase + target;
            for (const auto sourceOffset : sourceOffsets) {
                const auto srcAddr = loadBase + pageDest[page] + sourceOffset;
                const auto value = sourceKind == 8
                    ? targetAddr - (srcAddr + 4) : targetAddr;
                writePartial32(image, pageDest[page], pageCap[page],
                               sourceOffset, value);
            }
        }
    }
    return image;
}

PeImage loadPeImage(const std::filesystem::path& path, std::uint32_t loadBase)
{
    const auto file = readFile(path);
    requireRange(file, 0, 0x40);
    if (file[0] != 'M' || file[1] != 'Z')
        throw std::runtime_error("not an MZ/PE image");
    const auto pe = static_cast<std::size_t>(read32(file, 0x3C));
    requireRange(file, pe, 24);
    if (std::memcmp(file.data() + pe, "PE\0\0", 4) != 0)
        throw std::runtime_error("not a PE image");
    const auto machine = read16(file, pe + 4);
    const auto sectionCount = read16(file, pe + 6);
    const auto optSize = read16(file, pe + 20);
    const auto opt = pe + 24;
    requireRange(file, opt, optSize);
    if (machine != 0x14C || read16(file, opt) != 0x10B)
        throw std::runtime_error("not a 32-bit PE32 image");
    const auto imageBase = read32(file, opt + 28);
    const auto sizeOfImage = read32(file, opt + 56);
    std::vector<std::uint8_t> image(alignUp(sizeOfImage, 0x1000));
    const auto secTable = opt + optSize;
    requireRange(file, secTable, static_cast<std::size_t>(sectionCount) * 40);
    for (std::uint16_t i = 0; i < sectionCount; ++i) {
        const auto rec = secTable + static_cast<std::size_t>(i) * 40;
        const auto rawSize = read32(file, rec + 16);
        const auto rawOff = read32(file, rec + 20);
        const auto vaddr = read32(file, rec + 12);
        if (rawSize == 0)
            continue;
        requireRange(file, rawOff, rawSize);
        if (vaddr > image.size() || rawSize > image.size() - vaddr)
            throw std::runtime_error("PE section outside image");
        std::copy_n(file.begin() + rawOff, rawSize, image.begin() + vaddr);
    }

    const auto delta = static_cast<std::int64_t>(loadBase)
                     - static_cast<std::int64_t>(imageBase);
    if (delta != 0 && delta >= INT32_MIN && delta <= INT32_MAX) {
        const auto relocRva = read32(file, opt + 136);
        const auto relocSize = read32(file, opt + 140);
        if (relocRva == 0 || relocSize == 0)
            throw std::runtime_error("PE image cannot be relocated");
        const auto relocEnd = static_cast<std::size_t>(relocRva + relocSize);
        auto cursor = static_cast<std::size_t>(relocRva);
        while (cursor < relocEnd) {
            requireRange(file, cursor, 8);
            const auto pageRva = read32(file, cursor);
            const auto blockSize = read32(file, cursor + 4);
            if (blockSize < 8 || blockSize > relocEnd - cursor)
                throw std::runtime_error("invalid PE relocation block");
            for (std::size_t entry = cursor + 8; entry < cursor + blockSize; entry += 2) {
                const auto word = read16(file, entry);
                const auto type = word >> 12;
                const auto offset = word & 0xFFFu;
                if (type == 0)
                    continue;
                if (type != 3)
                    throw std::runtime_error("unsupported PE relocation type");
                const auto target = static_cast<std::size_t>(pageRva + offset);
                requireRange(file, target, 4);
                const auto current = read32(file, target);
                const auto relocated = static_cast<std::uint32_t>(
                    static_cast<std::int64_t>(current) + delta);
                image[target] = static_cast<std::uint8_t>(relocated);
                image[target + 1] = static_cast<std::uint8_t>(relocated >> 8);
                image[target + 2] = static_cast<std::uint8_t>(relocated >> 16);
                image[target + 3] = static_cast<std::uint8_t>(relocated >> 24);
            }
            cursor += blockSize;
        }
    } else if (delta != 0) {
        throw std::runtime_error("PE relocation delta out of range");
    }

    PeImage result;
    result.imageBase = loadBase;
    result.image = std::move(image);
    const auto importRva = read32(file, opt + 104);
    const auto importSize = read32(file, opt + 108);
    if (importRva && importSize) {
        auto desc = static_cast<std::size_t>(importRva);
        while (true) {
            requireRange(file, desc, 20);
            const auto ilt = read32(file, desc);
            const auto nameRva = read32(file, desc + 12);
            const auto iatRva = read32(file, desc + 16);
            if (!ilt && !nameRva && !iatRva)
                break;
            const auto dll = readCString(file, nameRva);
            auto thunk = static_cast<std::size_t>(ilt ? ilt : iatRva);
            std::uint32_t index = 0;
            while (true) {
                const auto value = read32(file, thunk + index * 4);
                if (!value)
                    break;
                std::string func;
                if (value & 0x80000000u) {
                    char buf[16] {};
                    std::snprintf(buf, sizeof(buf), "ord%04x", value & 0xFFFFu);
                    func = buf;
                } else {
                    func = readCString(file, value + 2);
                }
                result.imports.push_back({dll, func, iatRva + index * 4});
                ++index;
            }
            desc += 20;
        }
    }
    return result;
}

} // namespace ecw
