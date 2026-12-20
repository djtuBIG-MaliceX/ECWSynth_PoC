#include "ecw_synth.h"
#include "image_loader.h"
#include "vxd_compiled.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace ecw {
namespace {

constexpr std::uint32_t kLinkedBase = 0x10000;
// Preferred addresses for the first instance only, preserving byte-identical
// output with the historical single-instance/Python path. Every other instance
// (and instance 0 on collision) uses arbitrary VirtualAlloc addresses with
// relocations applied at allocation time.
constexpr std::uint32_t kCanonicalImageBase = 0x30000000;
constexpr std::uint32_t kCanonicalArenaBase = 0x40000000;
constexpr std::uint32_t kBlockBytes = 1024;
constexpr std::size_t kArenaBytes = 64u * 1024u * 1024u;

std::recursive_mutex gEngineMutex;
int gSynthInstanceCount = 0;

std::uint32_t readMem32(std::uint32_t addr) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(
        static_cast<std::uintptr_t>(addr));
}

void writeMem32(std::uint32_t addr, std::uint32_t value) noexcept
{
    *reinterpret_cast<volatile std::uint32_t*>(
        static_cast<std::uintptr_t>(addr)) = value;
}

void* ptrFrom(std::uint32_t addr) noexcept
{
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(addr));
}

template <typename Fn>
std::uint32_t codeAddr(Fn fn) noexcept
{
    static_assert(sizeof(Fn) == sizeof(std::uint32_t));
    std::uint32_t value = 0;
    std::memcpy(&value, &fn, sizeof(value));
    return value;
}

struct VirtualFreeDeleter {
    void operator()(std::uint8_t* pointer) const noexcept
    {
        if (pointer != nullptr)
            VirtualFree(pointer, 0, MEM_RELEASE);
    }
};

using VirtualMapping = std::unique_ptr<std::uint8_t, VirtualFreeDeleter>;

class Arena {
public:
    Arena() = default;

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    bool open(std::uint32_t preferredBase) noexcept
    {
        if (base_ != nullptr)
            return true;
        // Reserve the preferred address when requested; otherwise let the OS
        // pick any free range. Pages are committed lazily by alloc().
        if (preferredBase != 0) {
            base_.reset(static_cast<std::uint8_t*>(VirtualAlloc(
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(preferredBase)),
                kArenaBytes, MEM_RESERVE, PAGE_NOACCESS)));
        }
        if (base_ == nullptr) {
            base_.reset(static_cast<std::uint8_t*>(VirtualAlloc(
                nullptr, kArenaBytes, MEM_RESERVE, PAGE_NOACCESS)));
        }
        if (base_ == nullptr)
            return false;
        baseAddr_ = static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(base_.get()));
        used_ = 0;
        committed_ = 0;
        return true;
    }

    std::uint32_t alloc(std::uint32_t size) noexcept
    {
        if (base_ == nullptr)
            return 0;
        const std::size_t need = std::max<std::size_t>(size, 0x10);
        const std::size_t start = (used_ + 15) & ~std::size_t { 15 };
        if (start > kArenaBytes || need > kArenaBytes - start)
            return 0;
        const std::size_t end = start + need;
        const std::size_t commitEnd = (end + 0xFFF) & ~std::size_t { 0xFFF };
        if (commitEnd > committed_) {
            void* committed = VirtualAlloc(base_.get() + committed_,
                                           commitEnd - committed_, MEM_COMMIT,
                                           PAGE_READWRITE);
            if (committed == nullptr)
                return 0;
            committed_ = commitEnd;
        }
        void* memory = base_.get() + start;
        std::memset(memory, 0, need);
        used_ = end;
        return baseAddr_ + static_cast<std::uint32_t>(start);
    }

    bool owns(std::uint32_t address) const noexcept
    {
        return baseAddr_ != 0 && address >= baseAddr_
            && address < baseAddr_ + static_cast<std::uint32_t>(used_);
    }

private:
    VirtualMapping base_;
    std::uint32_t baseAddr_ = 0;
    std::size_t used_ = 0;
    std::size_t committed_ = 0;
};

enum class FakeKind {
    ifa,
    ifb,
    ifc,
    eng,
    str,
    cos,
    cosIf,
};

struct FakeObject {
    std::uint32_t* vtable;
    std::uint32_t kind;
    std::uint32_t iid;
};

template <typename Fn>
std::uint32_t fnAddr(Fn fn) noexcept
{
    return codeAddr(fn);
}

class SynthImpl;
SynthImpl* gActive = nullptr;
std::vector<std::string> gImportNames;
std::unordered_map<std::string, std::uint32_t> gImportStubIndex;
VirtualMapping gImportStubPage;
std::size_t gImportStubUsed = 0;

extern "C" std::uint32_t __cdecl ecw_call_vxd_ctrl(std::uint32_t);
extern "C" std::uint32_t __cdecl ecw_call_vxd_main(std::uint32_t,
                                                   std::uint32_t);

std::string wideToAcp(const std::wstring& wide) noexcept
{
    if (wide.empty())
        return {};
    try {
        const int needed = WideCharToMultiByte(
            CP_ACP, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
            nullptr, nullptr);
        if (needed <= 0)
            return {};
        std::string out(static_cast<std::size_t>(needed), '\0');
        WideCharToMultiByte(CP_ACP, 0, wide.data(), static_cast<int>(wide.size()),
                            out.data(), needed, nullptr, nullptr);
        return out;
    } catch (...) {
        return {};
    }
}

std::wstring acpToWide(const std::string& ansi) noexcept
{
    if (ansi.empty())
        return {};
    try {
        const int needed = MultiByteToWideChar(
            CP_ACP, 0, ansi.data(), static_cast<int>(ansi.size()), nullptr, 0);
        if (needed <= 0)
            return {};
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_ACP, 0, ansi.data(),
                            static_cast<int>(ansi.size()), out.data(), needed);
        return out;
    } catch (...) {
        return {};
    }
}

std::string readCStringMem(std::uint32_t address, std::size_t maxLen = 4096)
{
    if (address == 0)
        return {};
    const char* p = static_cast<const char*>(ptrFrom(address));
    std::size_t n = 0;
    while (n < maxLen && p[n] != '\0')
        ++n;
    return std::string(p, n);
}

struct FileEntry {
    std::vector<std::uint8_t> data;
    std::size_t position = 0;
};

// ---- COM/service handlers (stdcall matches the driver's virtual methods) ----

extern "C" std::uint32_t __stdcall ifb_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall ifb_addref(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifb_release(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifb_get_config(std::uint32_t self,
                                                   std::uint32_t out);
extern "C" std::uint32_t __stdcall ifb_14(std::uint32_t self, std::uint32_t out,
                                          std::uint32_t zero);
extern "C" std::uint32_t __stdcall ifb_arg(std::uint32_t self,
                                           std::uint32_t arg);
extern "C" std::uint32_t __stdcall ifb_alloc(std::uint32_t self,
                                             std::uint32_t size,
                                             std::uint32_t flags);
extern "C" std::uint32_t __stdcall ifb_linear(std::uint32_t self,
                                              std::uint32_t handle);
extern "C" std::uint32_t __stdcall ifb_get_path(std::uint32_t self,
                                                std::uint32_t buf,
                                                std::uint32_t namePtr,
                                                std::uint32_t sizePtr);
extern "C" std::uint32_t __stdcall ifb_open(std::uint32_t self,
                                            std::uint32_t pathPtr,
                                            std::uint32_t extra,
                                            std::uint32_t outPtr);
extern "C" std::uint32_t __stdcall ifb_close(std::uint32_t self,
                                             std::uint32_t handle);
extern "C" std::uint32_t __stdcall ifb_seek(std::uint32_t self,
                                            std::uint32_t handle,
                                            std::uint32_t offset,
                                            std::uint32_t flags);
extern "C" std::uint32_t __stdcall ifb_read(std::uint32_t self,
                                            std::uint32_t handle,
                                            std::uint32_t buf,
                                            std::uint32_t flag,
                                            std::uint32_t count);

extern "C" std::uint32_t __stdcall ifa_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall ifa_addref(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifa_release(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifa_alloc(std::uint32_t self,
                                             std::uint32_t size,
                                             std::uint32_t flags);
extern "C" std::uint32_t __stdcall ifa_linear(std::uint32_t self,
                                              std::uint32_t handle);
extern "C" std::uint32_t __stdcall ifa_create_engine(std::uint32_t self,
                                                     std::uint32_t a1,
                                                     std::uint32_t a2,
                                                     std::uint32_t a3,
                                                     std::uint32_t out);

extern "C" std::uint32_t __stdcall ifc_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall ifc_addref(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifc_release(std::uint32_t self);
extern "C" std::uint32_t __stdcall ifc_80(std::uint32_t self,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall ifc_arg(std::uint32_t self,
                                           std::uint32_t arg);

extern "C" std::uint32_t __stdcall eng_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall eng_addref(std::uint32_t self);
extern "C" std::uint32_t __stdcall eng_release(std::uint32_t self);
extern "C" std::uint32_t __stdcall eng_create_stream(std::uint32_t self,
                                                     std::uint32_t a1,
                                                     std::uint32_t a2,
                                                     std::uint32_t a3,
                                                     std::uint32_t a4,
                                                     std::uint32_t out);

extern "C" std::uint32_t __stdcall str_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall str_addref(std::uint32_t self);
extern "C" std::uint32_t __stdcall str_release(std::uint32_t self);
extern "C" std::uint32_t __stdcall str_noarg(std::uint32_t self);
extern "C" std::uint32_t __stdcall str_arg(std::uint32_t self,
                                           std::uint32_t arg);
extern "C" std::uint32_t __stdcall str_pos(std::uint32_t self);

extern "C" std::uint32_t __stdcall cos_qi(std::uint32_t self, std::uint32_t iid,
                                          std::uint32_t out);
extern "C" std::uint32_t __stdcall cos_ref(std::uint32_t self);
extern "C" std::uint32_t __stdcall cos_14(std::uint32_t self, std::uint32_t a1,
                                          std::uint32_t a2);
extern "C" std::uint32_t __stdcall cos_1c(std::uint32_t self, std::uint32_t a1);
extern "C" std::uint32_t __stdcall cos_54(std::uint32_t self,
                                          std::uint32_t size);
extern "C" std::uint32_t __stdcall cos_58(std::uint32_t self,
                                          std::uint32_t a1);
extern "C" std::uint32_t __stdcall cos_b4(std::uint32_t self, std::uint32_t a1,
                                          std::uint32_t a2, std::uint32_t a3,
                                          std::uint32_t a4, std::uint32_t a5);
extern "C" std::uint32_t __stdcall cos_bc(std::uint32_t self, std::uint32_t a1,
                                          std::uint32_t a2);
extern "C" std::uint32_t __stdcall cosif_18(std::uint32_t self);
extern "C" std::uint32_t __stdcall cosif_1c(std::uint32_t self,
                                            std::uint32_t a1,
                                            std::uint32_t a2,
                                            std::uint32_t a3);
extern "C" std::uint32_t __stdcall cosif_2c(std::uint32_t self,
                                            std::uint32_t a1);

extern "C" __attribute__((noreturn)) void __stdcall ecw_trap_method()
{
    std::fprintf(stderr,
                 "ecwsynth-worker: unimplemented COM method (ret=%p)\n",
                 __builtin_return_address(0));
    std::fflush(stderr);
    ExitProcess(70);
}

extern "C" std::uint32_t __stdcall ecw_ex_alloc_pool(std::uint32_t poolType,
                                                     std::uint32_t size,
                                                     std::uint32_t tag);
extern "C" void __stdcall ecw_ex_free_pool(std::uint32_t ptr);
extern "C" std::uint32_t __stdcall ecw_interlocked_inc(std::uint32_t ptr);
extern "C" std::uint32_t __stdcall ecw_interlocked_dec(std::uint32_t ptr);
extern "C" std::uint32_t __stdcall ecw_interlocked_exchange(std::uint32_t ptr,
                                                            std::uint32_t value);

extern "C" __attribute__((noreturn)) void __cdecl ecw_import_trap(
    std::uint32_t index)
{
    if (index < gImportNames.size())
        std::fprintf(stderr, "ecwsynth-worker: unimplemented import %s\n",
                     gImportNames[index].c_str());
    else
        std::fprintf(stderr, "ecwsynth-worker: unimplemented import #%lu\n",
                     static_cast<unsigned long>(index));
    std::fflush(stderr);
    ExitProcess(86);
}

class SynthImpl {
public:
    SynthImpl(DriverKind kind, EngineMode mode,
              const std::filesystem::path& driverPath,
              const std::filesystem::path& ecwPath);
    ~SynthImpl();

    SynthImpl(const SynthImpl&) = delete;
    SynthImpl& operator=(const SynthImpl&) = delete;

    void sendMidi(std::uint32_t dword);
    void renderBlock(std::int16_t* outFrames);
    void setEffectsFlags(std::uint32_t flags);
    std::uint32_t effectsFlags() const;

    bool handleVxdService(CONTEXT* context, std::uintptr_t site) noexcept;

    Arena arena;
    DriverKind kind;
    EngineMode engineMode;
    std::filesystem::path driverPath;
    std::filesystem::path ecwPath;
    std::filesystem::path driverDir;

    std::uint32_t synth = 0;
    std::uint32_t port = 0;
    std::uint32_t buffer = 0;
    std::uint32_t halfBytes = 0;
    std::uint32_t state = 0;
    std::uint32_t renderer = 0;
    std::uint32_t flagsPtr = 0;

    std::uint32_t ifaceA = 0;
    std::uint32_t ifaceB = 0;
    std::uint32_t ifaceC = 0;
    std::uint32_t engineObj = 0;
    std::uint32_t streamObj = 0;
    std::uint32_t cosObj = 0;
    std::uint32_t crsBuf = 0;
    std::uint32_t inputBuf = 0;
    std::uint32_t outputBuf = 0;
    std::uint32_t fakeDdb = 0;
    std::uint32_t fakeDevinfo = 0;

    std::uint32_t configOut = 0;
    std::uint32_t nextHandle = 0x1000;
    std::uint32_t nextFh = 0x5000;
    std::unordered_map<std::uint32_t, FileEntry> files;

    std::unique_ptr<CompiledVxdSynth> compiled;

    bool instanceCounted = false;
    bool preferCanonicalBase = false;
    std::uint32_t imageBase = kCanonicalImageBase;
    std::uint32_t mappedDelta = kCanonicalImageBase - kLinkedBase;
    VirtualMapping mappedImage;
    std::size_t mappedImageSize = 0;
    PVOID exceptionHandler = nullptr;

    std::uint32_t mapped(std::uint32_t linkedAddress) const noexcept
    {
        return linkedAddress + mappedDelta;
    }

    std::string readPath(std::uint32_t addr) const;
    std::uint32_t getPath(std::uint32_t buf, std::uint32_t namePtr,
                          std::uint32_t sizePtr) noexcept;
    std::uint32_t openFile(std::uint32_t pathPtr,
                           std::uint32_t outPtr) noexcept;
    std::uint32_t readFile(std::uint32_t handle, std::uint32_t buf,
                           std::uint32_t count) noexcept;
    std::uint32_t seekFile(std::uint32_t handle,
                           std::uint32_t offset) noexcept;
    void closeFile(std::uint32_t handle) noexcept;

    std::uint32_t makeFake(FakeKind kind, std::uint32_t iid = 0);
    void setupVtable(FakeObject* object, std::uint32_t* vtable);
    std::uint32_t makeCosIf(std::uint32_t iid);

    VirtualMapping allocateImageMemory(std::size_t mappedSize,
                                       std::uint32_t preferredBase) noexcept;
    void installImageMapping(VirtualMapping memory, std::size_t mappedSize,
                             const std::vector<std::uint8_t>& image) noexcept;
    std::uint32_t makeImportStub(const std::string& dll,
                                 const std::string& name);
    void patchPeImports(const std::vector<PeImport>& imports);
    void bootVxd();
    void bootWdm();
    void cleanup() noexcept;

    static LONG CALLBACK vehEntry(PEXCEPTION_POINTERS details);
};

class ActiveGuard {
public:
    explicit ActiveGuard(SynthImpl* self) noexcept
        : previous_(gActive)
    {
        gActive = self;
    }

    ~ActiveGuard()
    {
        gActive = previous_;
    }

    ActiveGuard(const ActiveGuard&) = delete;
    ActiveGuard& operator=(const ActiveGuard&) = delete;

private:
    SynthImpl* previous_;
};

extern "C" std::uint32_t __stdcall ecw_ex_alloc_pool(std::uint32_t,
                                                     std::uint32_t size,
                                                     std::uint32_t)
{
    if (gActive == nullptr)
        return 0;
    return gActive->arena.alloc(std::max<std::uint32_t>(size, 0x10));
}

extern "C" void __stdcall ecw_ex_free_pool(std::uint32_t)
{
}

extern "C" std::uint32_t __stdcall ecw_interlocked_inc(std::uint32_t address)
{
    if (address == 0)
        return 0;
    auto* value = static_cast<volatile std::uint32_t*>(ptrFrom(address));
    const std::uint32_t next = *value + 1;
    *value = next;
    return next;
}

extern "C" std::uint32_t __stdcall ecw_interlocked_dec(std::uint32_t address)
{
    if (address == 0)
        return 0;
    auto* value = static_cast<volatile std::uint32_t*>(ptrFrom(address));
    const std::uint32_t next = *value - 1;
    *value = next;
    return next;
}

extern "C" std::uint32_t __stdcall ecw_interlocked_exchange(
    std::uint32_t address, std::uint32_t value)
{
    if (address == 0)
        return 0;
    auto* target = static_cast<volatile std::uint32_t*>(ptrFrom(address));
    const std::uint32_t previous = *target;
    *target = value;
    return previous;
}

// ---- directory/file helpers ----

std::string SynthImpl::readPath(std::uint32_t addr) const
{
    return readCStringMem(addr);
}

std::uint32_t SynthImpl::getPath(std::uint32_t buf, std::uint32_t namePtr,
                                 std::uint32_t sizePtr) noexcept
{
    try {
        const auto name = readCStringMem(namePtr);
        std::string lower = name;
        for (auto& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::filesystem::path path;
        if (lower == "default.ecw") {
            path = ecwPath;
        } else {
            const auto wideName = acpToWide(name);
            path = std::filesystem::path(wideName);
            if (path.is_relative())
                path = driverDir / path;
        }
        const auto bytes = wideToAcp(path.wstring());
        std::uint32_t capacity = sizePtr ? readMem32(sizePtr) : 0;
        if (capacity == 0)
            capacity = 0x400;
        capacity = std::min<std::uint32_t>(capacity, 0x10000);
        const std::size_t copy = capacity > 1
            ? std::min<std::size_t>(bytes.size(), capacity - 1) : 0;
        if (buf != 0) {
            if (copy)
                std::memcpy(ptrFrom(buf), bytes.data(), copy);
            static_cast<std::uint8_t*>(ptrFrom(buf))[copy] = 0;
        }
        if (sizePtr != 0)
            writeMem32(sizePtr, static_cast<std::uint32_t>(copy + 1));
        return 0;
    } catch (...) {
        return 0;
    }
}

std::uint32_t SynthImpl::openFile(std::uint32_t pathPtr,
                                  std::uint32_t outPtr) noexcept
{
    try {
        const auto ansi = readCStringMem(pathPtr);
        auto path = std::filesystem::path(acpToWide(ansi));
        if (path.is_relative())
            path = driverDir / path;
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input) {
            if (outPtr != 0)
                writeMem32(outPtr, 0);
            return 0x80004005u;
        }
        const auto end = input.tellg();
        if (end < 0) {
            if (outPtr != 0)
                writeMem32(outPtr, 0);
            return 0x80004005u;
        }
        FileEntry entry;
        entry.data.resize(static_cast<std::size_t>(end));
        if (!entry.data.empty()) {
            input.seekg(0);
            input.read(reinterpret_cast<char*>(entry.data.data()),
                       static_cast<std::streamsize>(entry.data.size()));
            if (!input) {
                if (outPtr != 0)
                    writeMem32(outPtr, 0);
                return 0x80004005u;
            }
        }
        const std::uint32_t handle = nextFh++;
        files.emplace(handle, std::move(entry));
        if (outPtr != 0)
            writeMem32(outPtr, handle);
        return 0;
    } catch (...) {
        if (outPtr != 0)
            writeMem32(outPtr, 0);
        return 0x80004005u;
    }
}

std::uint32_t SynthImpl::readFile(std::uint32_t handle, std::uint32_t buf,
                                  std::uint32_t count) noexcept
{
    auto it = files.find(handle);
    if (it == files.end() || buf == 0 || count == 0)
        return 0;
    auto& entry = it->second;
    if (entry.position >= entry.data.size())
        return 0;
    const std::size_t available = entry.data.size() - entry.position;
    const std::size_t take = std::min<std::size_t>(count, available);
    std::memcpy(ptrFrom(buf), entry.data.data() + entry.position, take);
    entry.position += take;
    return static_cast<std::uint32_t>(take);
}

std::uint32_t SynthImpl::seekFile(std::uint32_t handle,
                                  std::uint32_t offset) noexcept
{
    auto it = files.find(handle);
    if (it == files.end())
        return 0x80004005u;
    it->second.position = offset;
    return 0;
}

void SynthImpl::closeFile(std::uint32_t handle) noexcept
{
    files.erase(handle);
}

// ---- interface vtables ----

std::uint32_t SynthImpl::makeFake(FakeKind kind, std::uint32_t iid)
{
    const std::uint32_t objAddr = arena.alloc(0x100);
    const std::uint32_t tableAddr = arena.alloc(0x200 * 4);
    if (objAddr == 0 || tableAddr == 0)
        throw std::runtime_error("native synth arena exhausted creating objects");
    auto* obj = static_cast<FakeObject*>(ptrFrom(objAddr));
    auto* vtable = static_cast<std::uint32_t*>(ptrFrom(tableAddr));
    for (std::size_t i = 0; i < 0x200; ++i)
        vtable[i] = fnAddr(&ecw_trap_method);
    obj->vtable = vtable;
    obj->kind = static_cast<std::uint32_t>(kind);
    obj->iid = iid;
    setupVtable(obj, vtable);
    return objAddr;
}

void SynthImpl::setupVtable(FakeObject* object, std::uint32_t* vtable)
{
    auto set = [&](std::uint32_t off, auto fn) {
        vtable[off / 4] = fnAddr(fn);
    };
    switch (static_cast<FakeKind>(object->kind)) {
    case FakeKind::ifb:
        set(0x000, &ifb_qi);
        set(0x004, &ifb_addref);
        set(0x008, &ifb_release);
        set(0x00C, &ifb_get_config);
        set(0x014, &ifb_14);
        set(0x01C, &ifb_arg);
        set(0x020, &ifb_arg);
        set(0x024, &ifb_alloc);
        set(0x02C, &ifb_arg);
        set(0x030, &ifb_arg);
        set(0x034, &ifb_arg);
        set(0x038, &ifb_linear);
        set(0x108, &ifb_get_path);
        set(0x0DC, &ifb_open);
        set(0x0E0, &ifb_close);
        set(0x0EC, &ifb_seek);
        set(0x0E4, &ifb_read);
        break;
    case FakeKind::ifa:
        set(0x000, &ifa_qi);
        set(0x004, &ifa_addref);
        set(0x008, &ifa_release);
        set(0x024, &ifa_alloc);
        set(0x02C, &ifb_arg);
        set(0x030, &ifb_arg);
        set(0x034, &ifb_arg);
        set(0x038, &ifa_linear);
        set(0x068, &ifa_create_engine);
        break;
    case FakeKind::ifc:
        set(0x000, &ifc_qi);
        set(0x004, &ifc_addref);
        set(0x008, &ifc_release);
        set(0x080, &ifc_80);
        set(0x084, &ifc_arg);
        set(0x088, &ifc_arg);
        break;
    case FakeKind::eng:
        set(0x000, &eng_qi);
        set(0x004, &eng_addref);
        set(0x008, &eng_release);
        set(0x018, &eng_create_stream);
        break;
    case FakeKind::str:
        set(0x000, &str_qi);
        set(0x004, &str_addref);
        set(0x008, &str_release);
        set(0x00C, &str_noarg);
        set(0x014, &str_noarg);
        set(0x034, &str_arg);
        set(0x05C, &str_pos);
        set(0x068, &str_arg);
        set(0x08C, &str_arg);
        break;
    case FakeKind::cos:
        set(0x000, &cos_qi);
        set(0x004, &cos_ref);
        set(0x008, &cos_ref);
        set(0x014, &cos_14);
        set(0x01C, &cos_1c);
        set(0x020, &cos_1c);
        set(0x054, &cos_54);
        set(0x058, &cos_58);
        set(0x09C, &cos_1c);
        set(0x0B4, &cos_b4);
        set(0x0BC, &cos_bc);
        set(0x0CC, &cos_1c);
        set(0x124, &cos_bc);
        break;
    case FakeKind::cosIf:
        set(0x018, &cosif_18);
        set(0x01C, &cosif_1c);
        set(0x02C, &cosif_2c);
        set(0x038, &cosif_2c);
        break;
    }
}

std::uint32_t SynthImpl::makeCosIf(std::uint32_t iid)
{
    return makeFake(FakeKind::cosIf, iid);
}

// ---- COM handlers ----

std::uint32_t __stdcall ifb_qi(std::uint32_t self, std::uint32_t iid,
                               std::uint32_t out)
{
    if (gActive == nullptr)
        return 0x80004005u;
    const std::uint32_t target =
        (iid == 0x12B38u || iid == gActive->mapped(0x12B38u)
         || iid == 0x11F98u || iid == gActive->mapped(0x11F98u))
            ? gActive->ifaceC
            : gActive->ifaceB;
    if (out != 0)
        writeMem32(out, target);
    return self == 0 ? 0x80004005u : 0;
}

std::uint32_t __stdcall ifb_addref(std::uint32_t) { return 1; }
std::uint32_t __stdcall ifb_release(std::uint32_t) { return 0; }

std::uint32_t __stdcall ifb_get_config(std::uint32_t, std::uint32_t out)
{
    if (gActive == nullptr)
        return 0;
    if (gActive->configOut == 0)
        gActive->configOut = out;
    if (out != 0 && out == gActive->configOut) {
        writeMem32(out, 0);
        writeMem32(out + 4, 64);
    }
    return 0;
}

std::uint32_t __stdcall ifb_14(std::uint32_t, std::uint32_t out,
                               std::uint32_t)
{
    if (out != 0)
        writeMem32(out, 0);
    return 0;
}

std::uint32_t __stdcall ifb_arg(std::uint32_t, std::uint32_t) { return 0; }

std::uint32_t __stdcall ifb_alloc(std::uint32_t, std::uint32_t size,
                                  std::uint32_t)
{
    if (gActive == nullptr)
        return 0;
    return gActive->arena.alloc(std::max<std::uint32_t>(size, 0x100));
}

std::uint32_t __stdcall ifb_linear(std::uint32_t, std::uint32_t handle)
{
    if (gActive == nullptr || !gActive->arena.owns(handle))
        return 0;
    return handle;
}

std::uint32_t __stdcall ifb_get_path(std::uint32_t, std::uint32_t buf,
                                     std::uint32_t namePtr,
                                     std::uint32_t sizePtr)
{
    return gActive == nullptr ? 0 : gActive->getPath(buf, namePtr, sizePtr);
}

std::uint32_t __stdcall ifb_open(std::uint32_t, std::uint32_t pathPtr,
                                 std::uint32_t, std::uint32_t outPtr)
{
    return gActive == nullptr ? 0x80004005u
                              : gActive->openFile(pathPtr, outPtr);
}

std::uint32_t __stdcall ifb_close(std::uint32_t, std::uint32_t handle)
{
    if (gActive != nullptr)
        gActive->closeFile(handle);
    return 0;
}

std::uint32_t __stdcall ifb_seek(std::uint32_t, std::uint32_t handle,
                                 std::uint32_t offset, std::uint32_t)
{
    return gActive == nullptr ? 0x80004005u
                              : gActive->seekFile(handle, offset);
}

std::uint32_t __stdcall ifb_read(std::uint32_t, std::uint32_t handle,
                                 std::uint32_t buf, std::uint32_t,
                                 std::uint32_t count)
{
    return gActive == nullptr ? 0 : gActive->readFile(handle, buf, count);
}

std::uint32_t __stdcall ifa_qi(std::uint32_t self, std::uint32_t,
                               std::uint32_t out)
{
    if (out != 0)
        writeMem32(out, self);
    return 0;
}

std::uint32_t __stdcall ifa_addref(std::uint32_t) { return 1; }
std::uint32_t __stdcall ifa_release(std::uint32_t) { return 0; }

std::uint32_t __stdcall ifa_alloc(std::uint32_t, std::uint32_t size,
                                  std::uint32_t)
{
    if (gActive == nullptr)
        return 0;
    return gActive->arena.alloc(std::max<std::uint32_t>(size, 0x100));
}

std::uint32_t __stdcall ifa_linear(std::uint32_t, std::uint32_t handle)
{
    if (gActive == nullptr || !gActive->arena.owns(handle))
        return 0;
    return handle;
}

std::uint32_t __stdcall ifa_create_engine(std::uint32_t, std::uint32_t,
                                          std::uint32_t, std::uint32_t,
                                          std::uint32_t out)
{
    if (gActive == nullptr)
        return 0x80004005u;
    if (out != 0)
        writeMem32(out, gActive->engineObj);
    return 0;
}

std::uint32_t __stdcall ifc_qi(std::uint32_t self, std::uint32_t,
                               std::uint32_t out)
{
    if (out != 0)
        writeMem32(out, self);
    return 0;
}

std::uint32_t __stdcall ifc_addref(std::uint32_t) { return 1; }
std::uint32_t __stdcall ifc_release(std::uint32_t) { return 0; }

std::uint32_t __stdcall ifc_80(std::uint32_t, std::uint32_t out)
{
    if (out != 0)
        writeMem32(out, 0x2000);
    return 0;
}

std::uint32_t __stdcall ifc_arg(std::uint32_t, std::uint32_t) { return 0; }

std::uint32_t __stdcall eng_qi(std::uint32_t self, std::uint32_t,
                               std::uint32_t out)
{
    if (out != 0)
        writeMem32(out, self);
    return 0;
}

std::uint32_t __stdcall eng_addref(std::uint32_t) { return 1; }
std::uint32_t __stdcall eng_release(std::uint32_t) { return 0; }

std::uint32_t __stdcall eng_create_stream(std::uint32_t, std::uint32_t,
                                          std::uint32_t, std::uint32_t,
                                          std::uint32_t, std::uint32_t out)
{
    if (gActive == nullptr)
        return 0x80004005u;
    if (out != 0)
        writeMem32(out, gActive->streamObj);
    return 0;
}

std::uint32_t __stdcall str_qi(std::uint32_t self, std::uint32_t,
                               std::uint32_t out)
{
    if (out != 0)
        writeMem32(out, self);
    return 0;
}

std::uint32_t __stdcall str_addref(std::uint32_t) { return 1; }
std::uint32_t __stdcall str_release(std::uint32_t) { return 0; }
std::uint32_t __stdcall str_noarg(std::uint32_t) { return 0; }
std::uint32_t __stdcall str_arg(std::uint32_t, std::uint32_t) { return 0; }
std::uint32_t __stdcall str_pos(std::uint32_t) { return 0; }

std::uint32_t __stdcall cos_qi(std::uint32_t, std::uint32_t iid,
                               std::uint32_t out)
{
    if (gActive == nullptr)
        return 0x80004005u;
    const std::uint32_t object = gActive->makeCosIf(iid);
    if (out != 0)
        writeMem32(out, object);
    return 0;
}

std::uint32_t __stdcall cos_ref(std::uint32_t) { return 1; }
std::uint32_t __stdcall cos_14(std::uint32_t, std::uint32_t, std::uint32_t)
{
    return 0;
}
std::uint32_t __stdcall cos_1c(std::uint32_t, std::uint32_t) { return 0; }

std::uint32_t __stdcall cos_54(std::uint32_t, std::uint32_t size)
{
    if (gActive == nullptr)
        return 0;
    return gActive->arena.alloc(std::max<std::uint32_t>(size, 0x10));
}

std::uint32_t __stdcall cos_58(std::uint32_t, std::uint32_t) { return 0; }
std::uint32_t __stdcall cos_b4(std::uint32_t, std::uint32_t, std::uint32_t,
                               std::uint32_t, std::uint32_t, std::uint32_t)
{
    return 0;
}
std::uint32_t __stdcall cos_bc(std::uint32_t, std::uint32_t, std::uint32_t)
{
    return 0;
}

std::uint32_t __stdcall cosif_18(std::uint32_t) { return 0; }

std::uint32_t __stdcall cosif_1c(std::uint32_t self, std::uint32_t,
                                 std::uint32_t, std::uint32_t a3)
{
    if (self != 0 && a3 != 0) {
        const auto* object = static_cast<const FakeObject*>(
            ptrFrom(self));
        if (gActive != nullptr
            && (object->iid == 0x12B48u
                || object->iid == gActive->mapped(0x12B48u)))
            writeMem32(a3, 0x1111);
    }
    return 0;
}

std::uint32_t __stdcall cosif_2c(std::uint32_t, std::uint32_t) { return 0; }

// ---- driver boot / execution ----

VirtualMapping SynthImpl::allocateImageMemory(
    std::size_t mappedSize, std::uint32_t preferredBase) noexcept
{
    if (preferredBase != 0) {
        void* memory = VirtualAlloc(
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(preferredBase)),
            mappedSize, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (memory != nullptr)
            return VirtualMapping(static_cast<std::uint8_t*>(memory));
    }
    return VirtualMapping(static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, mappedSize, MEM_RESERVE | MEM_COMMIT,
                     PAGE_EXECUTE_READWRITE)));
}

void SynthImpl::installImageMapping(
    VirtualMapping memory, std::size_t mappedSize,
    const std::vector<std::uint8_t>& image) noexcept
{
    imageBase = static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(memory.get()));
    mappedDelta = imageBase - kLinkedBase;
    std::memcpy(memory.get(), image.data(), image.size());
    FlushInstructionCache(GetCurrentProcess(), memory.get(), image.size());
    mappedImage = std::move(memory);
    mappedImageSize = mappedSize;
}

std::uint32_t SynthImpl::makeImportStub(const std::string& dll,
                                        const std::string& name)
{
    const std::string fullName = dll + "!" + name;
    if (const auto existing = gImportStubIndex.find(fullName);
        existing != gImportStubIndex.end())
        return existing->second;
    if (!gImportStubPage) {
        gImportStubPage.reset(static_cast<std::uint8_t*>(VirtualAlloc(
            nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT,
            PAGE_EXECUTE_READWRITE)));
        if (!gImportStubPage)
            throw std::runtime_error("cannot allocate import stub page");
    }
    const std::uint32_t index =
        static_cast<std::uint32_t>(gImportNames.size());
    gImportNames.push_back(fullName);
    const std::size_t offset = (gImportStubUsed + 15) & ~std::size_t { 15 };
    if (offset > 0x10000 || 16 > 0x10000 - offset)
        throw std::runtime_error("import stub page exhausted");
    gImportStubUsed = offset + 16;
    std::uint8_t* stub = gImportStubPage.get() + offset;
    const std::uint32_t stubAddr = static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(stub));
    const std::uint32_t trapAddr = codeAddr(&ecw_import_trap);
    stub[0] = 0x68; // push imm32 idx
    std::memcpy(stub + 1, &index, 4);
    stub[5] = 0xB8; // mov eax, ecw_import_trap
    std::memcpy(stub + 6, &trapAddr, 4);
    stub[10] = 0xFF; // call eax
    stub[11] = 0xD0;
    stub[12] = 0xCC;
    gImportStubIndex.emplace(fullName, stubAddr);
    FlushInstructionCache(GetCurrentProcess(), stub, 16);
    return stubAddr;
}

void SynthImpl::patchPeImports(const std::vector<PeImport>& imports)
{
    for (const auto& imp : imports) {
        std::uint32_t address = 0;
        if (imp.name == "ExAllocatePoolWithTag")
            address = fnAddr(&ecw_ex_alloc_pool);
        else if (imp.name == "ExFreePool")
            address = fnAddr(&ecw_ex_free_pool);
        else if (imp.name == "InterlockedIncrement")
            address = fnAddr(&ecw_interlocked_inc);
        else if (imp.name == "InterlockedDecrement")
            address = fnAddr(&ecw_interlocked_dec);
        else if (imp.name == "InterlockedExchange")
            address = fnAddr(&ecw_interlocked_exchange);
        else
            address = makeImportStub(imp.dll, imp.name);
        writeMem32(imageBase + imp.iatRva, address);
    }
}

void SynthImpl::bootVxd()
{
    const auto probeImage = loadLeImage(driverPath, kLinkedBase);
    const std::size_t mappedSize =
        (probeImage.size() + 0xFFF) & ~std::size_t { 0xFFF };
    auto memory = allocateImageMemory(
        mappedSize, preferCanonicalBase ? kCanonicalImageBase : 0);
    if (!memory)
        throw std::runtime_error("cannot map driver image");
    const auto image = loadLeImage(
        driverPath, static_cast<std::uint32_t>(
                        reinterpret_cast<std::uintptr_t>(memory.get())));
    if (image.size() > mappedSize)
        throw std::runtime_error("driver image grew while mapping");
    installImageMapping(std::move(memory), mappedSize, image);

    ecw_call_vxd_ctrl(mapped(0x634EF));
    const auto mainObject = readMem32(mapped(0x3F88C));
    if (mainObject == 0)
        throw std::runtime_error("VxD dynamic init did not produce main object");
    ecw_call_vxd_main(mapped(0x5D530), mainObject);

    using FactoryFn = std::uint32_t(__cdecl*)(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t);
    const auto out = arena.alloc(4);
    const auto factory = reinterpret_cast<FactoryFn>(mapped(0x30560));
    std::uint32_t hr = factory(ifaceA, ifaceB, 0, out);
    const auto synthObject = readMem32(out);
    if ((hr & 0x80000000u) != 0 || synthObject == 0)
        throw std::runtime_error("VxD synth object creation failed");
    synth = synthObject;

    using InitFn = std::uint32_t(__stdcall*)(std::uint32_t, std::uint32_t);
    const auto init = reinterpret_cast<InitFn>(mapped(0x309F0));
    hr = init(synth + 4, 1);
    if ((hr & 0x80000000u) != 0 || readMem32(synth + 0x30) == 0)
        throw std::runtime_error("VxD synth state init failed");

    using StartFn = std::uint32_t(__stdcall*)(
        std::uint32_t, std::uint32_t, std::uint32_t);
    const auto portOut = arena.alloc(4);
    const auto start = reinterpret_cast<StartFn>(mapped(0x30B90));
    hr = start(synth, 0, portOut);
    const auto returnedPort = readMem32(portOut);
    if ((hr & 0x80000000u) != 0 || returnedPort == 0)
        throw std::runtime_error("VxD synth start/ECW load failed");
    port = returnedPort;

    state = readMem32(synth + 0x30);
    buffer = readMem32(synth + 0x48);
    halfBytes = readMem32(synth + 0x4C);
    if (buffer == 0 || halfBytes != kBlockBytes)
        throw std::runtime_error("unexpected VxD synth output buffer");
    renderer = state ? readMem32(state + 0x0C) : 0;
    flagsPtr = renderer ? readMem32(renderer + 0x14) : 0;
}

void SynthImpl::bootWdm()
{
    const auto probePe = loadPeImage(driverPath, kLinkedBase);
    const std::size_t mappedSize =
        (probePe.image.size() + 0xFFF) & ~std::size_t { 0xFFF };
    auto memory = allocateImageMemory(
        mappedSize, preferCanonicalBase ? kCanonicalImageBase : 0);
    if (!memory)
        throw std::runtime_error("cannot map driver image");
    const auto pe = loadPeImage(
        driverPath, static_cast<std::uint32_t>(
                        reinterpret_cast<std::uintptr_t>(memory.get())));
    if (pe.image.size() > mappedSize)
        throw std::runtime_error("driver image grew while mapping");
    installImageMapping(std::move(memory), mappedSize, pe.image);
    patchPeImports(pe.imports);

    using FactoryFn = std::uint32_t(__stdcall*)(
        std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t);
    const auto out = arena.alloc(4);
    const auto factory = reinterpret_cast<FactoryFn>(mapped(0x37093));
    std::uint32_t hr = factory(ifaceA, ifaceB, 0, out);
    const auto synthObject = readMem32(out);
    if ((hr & 0x80000000u) != 0 || synthObject == 0)
        throw std::runtime_error("WDM synth object creation failed");
    synth = synthObject;

    using InitFn = std::uint32_t(__stdcall*)(std::uint32_t, std::uint32_t);
    const auto init = reinterpret_cast<InitFn>(mapped(0x37421));
    hr = init(synth + 4, 1);
    if ((hr & 0x80000000u) != 0 || readMem32(synth + 0x30) == 0
        || readMem32(synth + 0x54) == 0)
        throw std::runtime_error("WDM synth state init failed");

    using StartFn = std::uint32_t(__stdcall*)(
        std::uint32_t, std::uint32_t, std::uint32_t);
    const auto portOut = arena.alloc(4);
    const auto start = reinterpret_cast<StartFn>(mapped(0x37565));
    hr = start(synth, 0, portOut);
    const auto returnedPort = readMem32(portOut);
    if ((hr & 0x80000000u) != 0 || returnedPort == 0)
        throw std::runtime_error("WDM synth start/ECW load failed");
    port = returnedPort;

    state = readMem32(synth + 0x30);
    buffer = readMem32(synth + 0x48);
    halfBytes = readMem32(synth + 0x4C);
    if (buffer == 0 || halfBytes != kBlockBytes)
        throw std::runtime_error("unexpected WDM synth output buffer");
    renderer = state ? readMem32(state + 0x0C) : 0;
    flagsPtr = renderer ? readMem32(renderer + 0x14) : 0;
}

SynthImpl::SynthImpl(DriverKind driverKind, EngineMode mode,
                     const std::filesystem::path& driverFile,
                     const std::filesystem::path& ecwFile)
    : kind(driverKind)
    , engineMode(mode)
    , driverPath(std::filesystem::absolute(driverFile))
    , ecwPath(std::filesystem::absolute(ecwFile))
    , driverDir(driverPath.parent_path())
{
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    if (!std::filesystem::exists(ecwPath))
        throw std::runtime_error("ECW bank not found: " + ecwPath.string());
    if (kind == DriverKind::wdm && engineMode == EngineMode::decompiled)
        throw std::runtime_error("decompiled engine is only available for the VxD driver");
    if (kind == DriverKind::vxd
        && (engineMode == EngineMode::decompiled
            || engineMode == EngineMode::automatic)) {
        // The default/native-decompiled CTAUD9X.VXD path is compiled directly
        // from the decompilation; EngineMode::native opts into mapping the
        // original driver image through bootVxd() below.
        compiled = std::make_unique<CompiledVxdSynth>(ecwPath);
        return;
    }
    if (!std::filesystem::exists(driverPath))
        throw std::runtime_error("driver not found: " + driverPath.string());

    preferCanonicalBase = gSynthInstanceCount == 0;
    ++gSynthInstanceCount;
    instanceCounted = true;

    try {
        if (!arena.open(preferCanonicalBase ? kCanonicalArenaBase : 0))
            throw std::runtime_error(
                "cannot reserve native synth arena");

        crsBuf = arena.alloc(0x100);
        inputBuf = arena.alloc(0x200);
        outputBuf = arena.alloc(0x100);
        fakeDdb = arena.alloc(0x100);
        fakeDevinfo = arena.alloc(0x100);
        cosObj = makeFake(FakeKind::cos);
        ifaceA = makeFake(FakeKind::ifa);
        ifaceB = makeFake(FakeKind::ifb);
        ifaceC = makeFake(FakeKind::ifc);
        engineObj = makeFake(FakeKind::eng);
        streamObj = makeFake(FakeKind::str);

        exceptionHandler = AddVectoredExceptionHandler(1, &SynthImpl::vehEntry);
        if (exceptionHandler == nullptr)
            throw std::runtime_error("cannot install native exception handler");

        ActiveGuard active(this);
        if (kind == DriverKind::vxd)
            bootVxd();
        else
            bootWdm();
    } catch (...) {
        cleanup();
        throw;
    }
}

SynthImpl::~SynthImpl()
{
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    cleanup();
}

void SynthImpl::cleanup() noexcept
{
    compiled.reset();
    if (exceptionHandler != nullptr) {
        RemoveVectoredExceptionHandler(exceptionHandler);
        exceptionHandler = nullptr;
    }
    if (gActive == this)
        gActive = nullptr;
    mappedImage.reset();
    mappedImageSize = 0;
    if (instanceCounted) {
        if (gSynthInstanceCount > 0)
            --gSynthInstanceCount;
        instanceCounted = false;
    }
    files.clear();
}

void SynthImpl::sendMidi(std::uint32_t dword)
{
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    if (compiled) {
        compiled->sendMidi(dword);
        return;
    }
    ActiveGuard active(this);
    if (kind == DriverKind::vxd) {
        using SendFn = std::uint32_t(__stdcall*)(
            std::uint32_t, std::uint32_t, std::uint32_t);
        const auto send = reinterpret_cast<SendFn>(mapped(0x311B0));
        send(port, dword, 0);
    } else {
        using SendFn = std::uint32_t(__stdcall*)(std::uint32_t, std::uint32_t);
        const auto send = reinterpret_cast<SendFn>(mapped(0x37922));
        send(synth, dword);
    }
}

void SynthImpl::renderBlock(std::int16_t* outFrames)
{
    if (outFrames == nullptr)
        throw std::runtime_error("native synth output buffer not initialized");
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    if (compiled) {
        compiled->renderBlock(outFrames);
        return;
    }
    if (buffer == 0 || halfBytes != kBlockBytes)
        throw std::runtime_error("native synth output buffer not initialized");
    ActiveGuard active(this);
    if (kind == DriverKind::vxd) {
        using RenderFn = std::uint32_t(__stdcall*)(std::uint32_t);
        const auto render = reinterpret_cast<RenderFn>(mapped(0x30D90));
        render(synth);
    } else {
        using RenderFn = std::uint32_t(__stdcall*)(std::uint32_t);
        const auto render = reinterpret_cast<RenderFn>(mapped(0x376FA));
        render(synth);
    }
    std::memcpy(outFrames, ptrFrom(buffer + halfBytes), kBlockBytes);
}

void SynthImpl::setEffectsFlags(std::uint32_t flags)
{
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    if (compiled) {
        compiled->setEffectsFlags(flags);
        return;
    }
    if (flagsPtr == 0)
        throw std::runtime_error("native renderer flags pointer not initialized");
    writeMem32(flagsPtr, flags);
}

std::uint32_t SynthImpl::effectsFlags() const
{
    std::lock_guard<std::recursive_mutex> lock(gEngineMutex);
    if (compiled)
        return compiled->effectsFlags();
    if (flagsPtr == 0)
        throw std::runtime_error("native renderer flags pointer not initialized");
    return readMem32(flagsPtr);
}

// ---- VxD INT 0x20 service emulation ----

bool SynthImpl::handleVxdService(CONTEXT* context, std::uintptr_t site) noexcept
{
    const auto* code = reinterpret_cast<const std::uint8_t*>(site);
    if (code[0] != 0xCD || code[1] != 0x20)
        return false;
    std::uint32_t token = 0;
    std::memcpy(&token, code + 2, 4);
    const std::uint32_t vxd = token >> 16;
    const std::uint32_t svc = token & 0xFFFFu;
    const bool high = (svc & 0x8000u) != 0;
    const std::uint32_t baseSvc = svc & 0x7FFFu;

    const auto stackAddress = static_cast<std::uint32_t>(context->Esp);
    std::uint32_t stack[8] {};
    for (std::size_t i = 0; i < 8; ++i)
        stack[i] = readMem32(stackAddress + static_cast<std::uint32_t>(i * 4));
    const std::uint32_t* callArgs = high ? stack + 1 : stack;

    std::uint32_t ret = 0;
    std::uint32_t edx = 0;
    std::uint32_t ebx = 0;
    bool setEbx = false;

    if (vxd == 1) {
        switch (baseSvc) {
        case 0x00: ret = 0x040A; break;
        case 0x01: ret = 1; ebx = 1; setEbx = true; break;
        case 0x03: ret = 1; ebx = 1; setEbx = true; break;
        case 0x04: ret = 1; break;
        case 0x1C: {
            const auto ax = static_cast<std::uint16_t>(context->Eax);
            if (ax == 0x141C)
                ret = inputBuf;
            else if (ax == 0x1810)
                ret = outputBuf;
            else
                ret = 0xFFFFFFFFu;
            break;
        }
        case 0x1D: ret = 0; break;
        case 0x25: ret = ++nextHandle; break;
        case 0x26:
        case 0x27:
        case 0x28: ret = 0; break;
        case 0x3F: ret = 0; break;
        case 0x4F:
            ret = arena.alloc(std::max<std::uint32_t>(callArgs[0], 4));
            break;
        case 0x50:
            ret = arena.alloc(std::max<std::uint32_t>(callArgs[1], 4));
            break;
        case 0x51: ret = 1; break;
        case 0x52: ret = 0; break;
        case 0x53: ret = 0; break;
        case 0x6F: {
            const auto buf = callArgs[0];
            if (buf != 0) {
                std::memset(ptrFrom(buf), 0, 0x40);
                writeMem32(buf + 0, 0x40000);
                writeMem32(buf + 4, 0x20000);
                writeMem32(buf + 8, 0x10000);
                writeMem32(buf + 12, 0x10000);
            }
            break;
        }
        case 0xA7:
            ret = arena.alloc(std::max<std::uint32_t>(callArgs[0], 0x100));
            break;
        default:
            ret = 0;
            break;
        }
    } else if (vxd == 0x27) {
        if (baseSvc == 1) {
            ret = fakeDdb;
            edx = fakeDevinfo;
        }
    } else if (vxd == 0x3FF8) {
        if (baseSvc == 1)
            ret = cosObj;
        else if (baseSvc == 2)
            ret = 1;
    } else if (vxd == 0x33) {
        ret = 0x13;
    }

    context->Eax = ret;
    context->Edx = edx;
    if (setEbx)
        context->Ebx = ebx;
    context->EFlags &= ~1u;
    if (high) {
        context->Eip = stack[0];
        context->Esp += 4;
    } else {
        context->Eip = static_cast<DWORD>(site + 6);
    }
    return true;
}

LONG CALLBACK SynthImpl::vehEntry(PEXCEPTION_POINTERS details)
{
    if (gActive == nullptr)
        return EXCEPTION_CONTINUE_SEARCH;
    auto* record = details->ExceptionRecord;
    auto* context = details->ContextRecord;
    const auto eip = static_cast<std::uintptr_t>(context->Eip);
    const auto* instruction = reinterpret_cast<const std::uint8_t*>(eip);

    const bool accessViolation = record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION;
    const bool privInstruction = record->ExceptionCode == EXCEPTION_PRIV_INSTRUCTION;

    if (accessViolation || privInstruction) {
        std::uintptr_t site = 0;
        if (instruction[0] == 0xCD && instruction[1] == 0x20)
            site = eip;
        else if (eip >= 2
                 && reinterpret_cast<const std::uint8_t*>(eip - 2)[0] == 0xCD
                 && reinterpret_cast<const std::uint8_t*>(eip - 2)[1] == 0x20)
            site = eip - 2;
        if (site != 0 && gActive->handleVxdService(context, site))
            return EXCEPTION_CONTINUE_EXECUTION;
    }

    if (privInstruction) {
        if (instruction[0] == 0xFA || instruction[0] == 0xFB) {
            context->Eip = static_cast<DWORD>(eip + 1);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (instruction[0] == 0x0F && instruction[1] == 0x20
            && instruction[2] == 0xC0) {
            context->Eax = 0;
            context->Eip = static_cast<DWORD>(eip + 3);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (instruction[0] == 0x0F && instruction[1] == 0x22
            && instruction[2] == 0xC0) {
            context->Eip = static_cast<DWORD>(eip + 3);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (instruction[0] == 0x0F && instruction[1] == 0x06) {
            context->Eip = static_cast<DWORD>(eip + 2);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (instruction[0] == 0xEC || instruction[0] == 0xED
            || instruction[0] == 0xE4 || instruction[0] == 0xE5) {
            context->Eax &= ~0xFFu;
            context->Eip = static_cast<DWORD>(
                eip + (instruction[0] == 0xE4 || instruction[0] == 0xE5 ? 2 : 1));
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (instruction[0] == 0xEE || instruction[0] == 0xEF
            || instruction[0] == 0xE6 || instruction[0] == 0xE7) {
            context->Eip = static_cast<DWORD>(
                eip + (instruction[0] == 0xE6 || instruction[0] == 0xE7 ? 2 : 1));
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }

    std::fprintf(
        stderr,
        "ecwsynth-worker: unhandled exception code=%08lx eip=%08lx "
        "offset=%08lx esp=%08lx eax=%08lx ebx=%08lx ecx=%08lx "
        "edx=%08lx esi=%08lx edi=%08lx ebp=%08lx bytes=%02x %02x %02x %02x\n",
        static_cast<unsigned long>(record->ExceptionCode),
        static_cast<unsigned long>(context->Eip),
        static_cast<unsigned long>(
            eip >= gActive->imageBase ? eip - gActive->imageBase : eip),
        static_cast<unsigned long>(context->Esp),
        static_cast<unsigned long>(context->Eax),
        static_cast<unsigned long>(context->Ebx),
        static_cast<unsigned long>(context->Ecx),
        static_cast<unsigned long>(context->Edx),
        static_cast<unsigned long>(context->Esi),
        static_cast<unsigned long>(context->Edi),
        static_cast<unsigned long>(context->Ebp),
        instruction[0], instruction[1], instruction[2], instruction[3]);
    std::fflush(stderr);
    ExitProcess(1);
}

} // namespace

class Synth::Impl {
public:
    Impl(DriverKind kind, EngineMode mode,
         const std::filesystem::path& driverPath,
         const std::filesystem::path& ecwPath)
        : core(kind, mode, driverPath, ecwPath)
    {
    }

    SynthImpl core;
};

Synth::Synth(DriverKind kind, const std::filesystem::path& driverPath,
             const std::filesystem::path& ecwPath, EngineMode mode)
    : impl(std::make_unique<Impl>(kind, mode, driverPath, ecwPath))
{
}

Synth::~Synth() = default;

void Synth::sendMidi(std::uint32_t dword)
{
    impl->core.sendMidi(dword);
}

void Synth::renderBlock(std::int16_t* outFrames)
{
    impl->core.renderBlock(outFrames);
}

void Synth::setEffectsFlags(std::uint32_t flags)
{
    impl->core.setEffectsFlags(flags);
}

std::uint32_t Synth::effectsFlags() const
{
    return impl->core.effectsFlags();
}

} // namespace ecw
