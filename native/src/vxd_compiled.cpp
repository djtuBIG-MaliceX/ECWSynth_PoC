#include "vxd_compiled.h"
#include "vxd_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

// Compile-time reconstruction of the CTAUD9X.VXD ECW software synthesizer.
// Function names fn_XXXXXX retain the original VxD virtual addresses so the
// port can be checked against the IDA/REA decompilation.

namespace ecw {
namespace {

using u8 = std::uint8_t;
using i8 = std::int8_t;
using u16 = std::uint16_t;
using i16 = std::int16_t;
using u32 = std::uint32_t;
using i32 = std::int32_t;
namespace tables = vxd::tables;

inline i32 add32(i32 a, i32 b) noexcept { return static_cast<i32>(static_cast<u32>(a) + static_cast<u32>(b)); }
inline i32 sub32(i32 a, i32 b) noexcept { return static_cast<i32>(static_cast<u32>(a) - static_cast<u32>(b)); }
inline i32 mul32(i32 a, i32 b) noexcept { return static_cast<i32>(static_cast<u32>(a) * static_cast<u32>(b)); }
inline i32 sar32(i32 v, int n) noexcept { return v >> n; }

constexpr u32 kInvalidIndex = 0xFFFFFFFFu;
constexpr u32 kVoiceCount = 64;
constexpr u32 kVoiceSize = 230;
constexpr u32 kChannelSize = 723;
constexpr u32 kChannelCount = 16;
constexpr u32 kStateSize = 200;
constexpr u32 kRendererSize = 0x1A62C;
constexpr u32 kBlockBytes = 1024;
constexpr u32 kHalfBlockBytes = 1024;

// VxD internal object offsets (see the IDA/REA decompilation).
constexpr u32 kStateMagic = 0x00;
constexpr u32 kStateVoiceCount = 0x04;
constexpr u32 kStateVoiceCount2 = 0x08;
constexpr u32 kStateRenderer = 0x0C;
constexpr u32 kStateVoices = 0x10;
constexpr u32 kStateChunk10 = 0x14;
constexpr u32 kStateChunk9 = 0x18;
constexpr u32 kStateChunk6 = 0x1C;
constexpr u32 kStateChunk5 = 0x20;
constexpr u32 kStateChunk8 = 0x24;
constexpr u32 kStateChunk7 = 0x28;
constexpr u32 kStateChunk1 = 0x2C;
constexpr u32 kStateChunk2 = 0x30;
constexpr u32 kStateChunk3 = 0x34;
constexpr u32 kStateChunk4 = 0x38;
constexpr u32 kStateChunk0 = 0x3C;
constexpr u32 kStateChunk11 = 0x40;
constexpr u32 kStateChannels = 0x44;
constexpr u32 kStateCurrentChannelNo = 0x84;
constexpr u32 kStateCurrentNote = 0x88;
constexpr u32 kStateCurrentVelocity = 0x8C;
constexpr u32 kStateCurrentChannel = 0x90;
constexpr u32 kStateCurrentInstrument = 0x94;
constexpr u32 kStateChunk10Pages = 0x98;
constexpr u32 kStateChunk9Pages = 0x9C;
constexpr u32 kStateChunk6Pages = 0xA0;
constexpr u32 kStateChunk5Pages = 0xA4;
constexpr u32 kStateChunk8Pages = 0xA8;
constexpr u32 kStateChunk7Pages = 0xAC;
constexpr u32 kStateChunk1Pages = 0xB0;
constexpr u32 kStateChunk2Pages = 0xB4;
constexpr u32 kStateChunk3Pages = 0xB8;
constexpr u32 kStateChunk4Pages = 0xBC;
constexpr u32 kStateChunk0Pages = 0xC0;
constexpr u32 kStateChunk11Pages = 0xC4;

constexpr u32 kRendererState = 0x00;
constexpr u32 kRendererWorkArray = 0x04;
constexpr u32 kRendererFlags = 0x08;
constexpr u32 kRendererDest = 0x0C;
constexpr u32 kRendererVoiceCount = 0x10;
constexpr u32 kRendererFlagsPtr = 0x14;
constexpr u32 kRendererWorkArray2 = 0x18;
constexpr u32 kRendererReverb = 0x1C;
constexpr u32 kRendererChorus = 0x20;
constexpr u32 kRendererSpatial1 = 0x24;
constexpr u32 kRendererSpatial2 = 0x28;
constexpr u32 kRendererPanBuf = 0x2C;
constexpr u32 kRendererMixOut = 0x142C;
constexpr u32 kRendererMixCopy = 0x1C2C;
constexpr u32 kRendererReverbBase = 0x2498;
constexpr u32 kRendererChorusBase = 0x17CC4;
constexpr u32 kRendererSpatial1Base = 0x194D8;
constexpr u32 kRendererSpatial2Base = 0x1A4D8;

constexpr u32 kWorkFlags = 0x00;
constexpr u32 kWorkSample = 0x04;
constexpr u32 kWorkLoopLen = 0x08;
constexpr u32 kWorkEnd = 0x0C;
constexpr u32 kWorkStep = 0x10;
constexpr u32 kWorkPos = 0x14;
constexpr u32 kWorkGain = 0x18;
constexpr u32 kWorkCounter = 0x1C;
constexpr u32 kWorkDelta = 0x20;
constexpr u32 kWorkLoopPtr = 0x24;
constexpr u32 kWorkLoopLen2 = 0x28;

constexpr u32 kVoiceState = 0x00;
constexpr u32 kVoiceIndex = 0x04;
constexpr u32 kVoiceNext = 0x08;
constexpr u32 kVoiceNote = 0x0C;
constexpr u32 kVoiceVelocity = 0x0D;
constexpr u32 kVoiceField0E = 0x0E;
constexpr u32 kVoiceField0F = 0x0F;
constexpr u32 kVoiceEnvState = 0x10;
constexpr u32 kVoiceEnvValue = 0x12;
constexpr u32 kVoiceField14 = 0x14;
constexpr u32 kVoiceStepFn = 0x16;
constexpr u32 kVoiceStopFn = 0x1A;
constexpr u32 kVoiceChannel = 0x1E;
constexpr u32 kVoiceZone = 0x22;
constexpr u32 kVoiceInstrument = 0x26;
constexpr u32 kVoiceSampleHeader = 0x2A;
constexpr u32 kVoiceField2E = 0x2E;
constexpr u32 kVoicePitchBase = 0x2E;
constexpr u32 kVoiceEnvPitch = 0x30;
constexpr u32 kVoiceEnvPitchDelta = 0x34;
constexpr u32 kVoiceEnvPitchLimit = 0x38;
constexpr u32 kVoiceField3C = 0x3C;
constexpr u32 kVoicePitch = 0x3A;
constexpr u32 kVoicePanBucket = 0x5A;
constexpr u32 kVoiceGain = 0x60;
constexpr u32 kVoiceMode = 0x64;
constexpr u32 kVoiceEnvelope = 0x68;
constexpr u32 kVoiceEnv0 = 0x6A;
constexpr u32 kVoiceEnv1 = 0x8B;
constexpr u32 kVoiceEnv2 = 0xAC;
constexpr u32 kVoiceFieldC5 = 0xC5;
constexpr u32 kVoiceFieldCD = 0xCD;
constexpr u32 kVoiceVibrato = 0xCD;
constexpr u32 kVoiceFlagE5 = 0xE5;

constexpr u32 kChannelControllers = 0x00;
constexpr u32 kChannelNoteLists = 0x80;
constexpr u32 kChannelActiveBits = 0x288;
constexpr u32 kChannelSostenutoBits = 0x298;
constexpr u32 kChannelReleaseBits = 0x2A8;
constexpr u32 kChannelProgram = 0x2B8;
constexpr u32 kChannelBank = 0x2B9;
constexpr u32 kChannelBendRange = 0x2BA;
constexpr u32 kChannelRpnMsb = 0x2BB;
constexpr u32 kChannelRpnLsb = 0x2BC;
constexpr u32 kChannelDataEntryPtr = 0x2C5;
constexpr u32 kChannelPressure = 0x2C9;
constexpr u32 kChannelBendOffset = 0x2CB;
constexpr u32 kChannelBendRaw = 0x2CD;
constexpr u32 kChannelPendingMask = 0x2CF;

constexpr u32 kVoiceFnStart = 0x51800;
constexpr u32 kVoiceFnSlide = 0x51820;
constexpr u32 kVoiceFnRelease = 0x51830;
constexpr u32 kVoiceFnRun = 0x51840;
constexpr u32 kVoiceFnNull = 0x5D490;

class Arena {
public:
    Arena()
    {
        mem_.resize(kInitialSize, 0);
    }

    u32 alloc(u32 bytes)
    {
        const u32 need = std::max<u32>(bytes, 0x10u);
        const u32 start = (used_ + 15u) & ~15u;
        if (start > 0x7FFF0000u || need > 0x7FFF0000u - start)
            throw std::runtime_error("compiled VxD arena exhausted");
        if (start + need > mem_.size())
            mem_.resize(std::max<std::size_t>(start + need,
                                              std::max<std::size_t>(mem_.size() * 2,
                                                                    kInitialSize)),
                        0);
        std::memset(mem_.data() + start, 0, need);
        used_ = start + need;
        return start;
    }

    u8* raw(u32 addr) noexcept
    {
        return mem_.data() + addr;
    }

    const u8* raw(u32 addr) const noexcept
    {
        return mem_.data() + addr;
    }

    u8 r8(u32 addr) const noexcept
    {
        return mem_[addr];
    }

    i8 ri8(u32 addr) const noexcept
    {
        return static_cast<i8>(mem_[addr]);
    }

    u16 r16(u32 addr) const noexcept
    {
        u16 value;
        std::memcpy(&value, mem_.data() + addr, sizeof(value));
        return value;
    }

    i16 ri16(u32 addr) const noexcept
    {
        i16 value;
        std::memcpy(&value, mem_.data() + addr, sizeof(value));
        return value;
    }

    u32 r32(u32 addr) const noexcept
    {
        u32 value;
        std::memcpy(&value, mem_.data() + addr, sizeof(value));
        return value;
    }

    i32 ri32(u32 addr) const noexcept
    {
        i32 value;
        std::memcpy(&value, mem_.data() + addr, sizeof(value));
        return value;
    }

    float rf32(u32 addr) const noexcept
    {
        float value;
        std::memcpy(&value, mem_.data() + addr, sizeof(value));
        return value;
    }

    void w8(u32 addr, u8 value) noexcept
    {
        mem_[addr] = value;
    }

    void w16(u32 addr, u16 value) noexcept
    {
        std::memcpy(mem_.data() + addr, &value, sizeof(value));
    }

    void w32(u32 addr, u32 value) noexcept
    {
        std::memcpy(mem_.data() + addr, &value, sizeof(value));
    }

    void wi32(u32 addr, i32 value) noexcept
    {
        std::memcpy(mem_.data() + addr, &value, sizeof(value));
    }

    void wf32(u32 addr, float value) noexcept
    {
        std::memcpy(mem_.data() + addr, &value, sizeof(value));
    }

    void zero(u32 addr, std::size_t bytes) noexcept
    {
        std::memset(mem_.data() + addr, 0, bytes);
    }

private:
    static constexpr std::size_t kInitialSize = 0x10000;
    std::vector<u8> mem_;
    u32 used_ = 0x10000;
};

struct State;
struct Renderer;

struct Engine {
    explicit Engine(const std::filesystem::path& ecwPath);
    ~Engine();

    Arena mem;
    std::filesystem::path ecwPath;

    u32 state = 0;
    u32 renderer = 0;
    u32 voices = 0;
    u32 outputBuffer = 0;
    u32 fileConfig = 0; // temporary 24-dword copied config block
    u32 defaultDataEntry = 0;

    // Helpers matching the driver's raw operations.
    u8 r8(u32 a) const { return mem.r8(a); }
    i8 ri8(u32 a) const { return mem.ri8(a); }
    u16 r16(u32 a) const { return mem.r16(a); }
    i16 ri16(u32 a) const { return mem.ri16(a); }
    u32 r32(u32 a) const { return mem.r32(a); }
    i32 ri32(u32 a) const { return mem.ri32(a); }
    float rf32(u32 a) const { return mem.rf32(a); }
    void w8(u32 a, u8 v) { mem.w8(a, v); }
    void w16(u32 a, u16 v) { mem.w16(a, v); }
    void w32(u32 a, u32 v) { mem.w32(a, v); }
    void wi32(u32 a, i32 v) { mem.wi32(a, v); }
    void wf32(u32 a, float v) { mem.wf32(a, v); }
    void zero(u32 a, std::size_t n) { mem.zero(a, n); }

    u32 channelPtr(uint32_t channel) const
    {
        return r32(state + kStateChannels + channel * 4);
    }

    u32 voicePtr(uint32_t index) const
    {
        return voices + index * kVoiceSize;
    }

    u32 workPtr(uint32_t index) const
    {
        return r32(renderer + kRendererWorkArray) + index * 64;
    }

    void loadEcw();
    void initState();
    void initRenderer();
    void initChannelsAndVoices();
    void fn_4ec60(u32 cfg);
    void initEffects();

    // ECW and instrument mapping.
    u32 fn_5d740(u32 a2, u32 a3, u32 a4);
    int fn_4f780(u32 channel);
    int fn_4f930(u32 program, u32 bank, int flag);
    int fn_4f710();
    int fn_4fc10(int a2);
    int fn_4f750();

    // Envelope / controller support.
    void fn_42190(u32 env);
    void fn_421b0(u32 voice, u32 env, u32 sample);
    void fn_42260(u32 env, u32 sample, u32 header);
    void fn_422b0(u32 voice, u32 env);
    void fn_42330(u32 voice, u32 env, u32 sample);
    void fn_42470(u32 voice, u32 env, u32 sample, u32 velocity);
    void fn_42490(u32 voice, u32 env, u32 sample, u32 velocity);
    void fn_42520(u32 env);
    void fn_42540(u32 env, i16 value);
    void fn_425b0(u32 vib, u32 sample);
    void fn_42610(u32 vib, i16 arg);
    void fn_42680(u32 a1);
    i16 fn_426a0(u32 a1, i16 a2);
    void fn_42720(u32 src, u32 dst);
    void fn_408e0(u32 channel, u8 cc);

    // Channel / voice lifecycle.
    void fn_407b0(u32 channel);
    void fn_40840(u32 channel);
    void fn_4ed70();
    void fn_4eda0();
    void fn_4ee20(int channel);
    void fn_4ee90(int channel);
    void fn_4ef40(u32 midi);
    void fn_4f0f0(u32 channel, u32 note, u32 velocity);
    void fn_4f1b0(u32 channel, u32 note, u32 velocity);
    void fn_4f260();
    void fn_4f350(u32 channel);
    void fn_4f3f0(u32 channel);
    void fn_4f4c0(u32 channel);
    void fn_4f4f0(u32 channel, u32 cc, u32 value);
    void fn_4f690(u32 channel, u32 lsb, u32 msb);
    u32 fn_4fde0();
    void fn_4fee0();
    u32 fn_50010(u32 note);
    u32 fn_50060();
    u32 fn_501a0(u32 note);
    void fn_4fd40(u32 dest);
    void fn_3c390();
    void fn_3cc80(u32 dest, u32 src);
    void fn_40ad0(u32 stateBase, u32 mix, u32 flags);
    void fn_40cd0(u32 stateBase, u32 mix);
    void fn_4e040(u32 stateBase, u32 mix, u32 flags);
    void fn_4e520(u32 stateBase, u32 mix, u32 delay, u32 selector, u32 channel);
    void fn_61220(u32 stateBase, u32 mix);

    void callVoiceFn(u32 fn, u32 voice);
    void fn_4c9d0();
    void fn_4ca10(u32 index);
    void fn_4ca60(u32 voice);
    void fn_4caa0(u32 voice);
    void fn_4cac0(u32 voice);
    void fn_4cb50(u32 voice);
    int fn_3b6e5(u32 out, u32 work);
    int fn_3b7e5(u32 out, u32 work);
    void fn_3bb60(u32 out, u32 work);
    void fn_3bc30(u32 out, u32 work);
    void fn_398a0(u32 out, u32 work);

    void fn_51820(u32 voice);
    void fn_51830(u32 voice);
    void fn_51840(u32 voice);
    void fn_51850(u32 voice);
    void fn_51860(u32 voice);
    void fn_518a0(u32 voice);
    u32 fn_518c0(u32 voice);
    void fn_51920(u32 voice, u32 zone, u32 a3);
    void fn_51ca0(u32 voice);
    void fn_51d30(u32 voice);
    void fn_51e90(u32 voice, u32 sample);
    void fn_52080(u32 voice);
    void fn_520c0(u32 voice);
    u32 fn_520e0(i16 pitch);

    void sendMidi(u32 dword);
    void renderBlock(i16* outFrames);
    void setEffectsFlags(u32 flags);
    u32 effectsFlags() const;
};

Engine::Engine(const std::filesystem::path& path)
    : ecwPath(path)
{
    loadEcw();
    initState();
    initRenderer();
    initChannelsAndVoices();

    // Equivalent of the VxD 0x30e40 stream-start path: copy the 96-byte ECW
    // configuration into the state, reset effect state, then render one
    // silent block exactly as the driver does while starting its stream.
    fn_4ec60(fileConfig);

    outputBuffer = mem.alloc(0x800);
    fn_4fd40(outputBuffer + kHalfBlockBytes);
}

Engine::~Engine() = default;

void Engine::loadEcw()
{
    std::ifstream input(ecwPath, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("ECW bank not found: " + ecwPath.string());
    const auto end = input.tellg();
    if (end < 0)
        throw std::runtime_error("cannot size ECW bank: " + ecwPath.string());
    std::vector<u8> file(static_cast<std::size_t>(end));
    if (!file.empty()) {
        input.seekg(0);
        input.read(reinterpret_cast<char*>(file.data()),
                   static_cast<std::streamsize>(file.size()));
        if (!input)
            throw std::runtime_error("cannot read ECW bank: " + ecwPath.string());
    }

    auto rd32 = [&](std::size_t off) -> u32 {
        if (off + 4 > file.size())
            throw std::runtime_error("truncated ECW bank");
        u32 value;
        std::memcpy(&value, file.data() + off, 4);
        return value;
    };

    if (file.size() < 16 || std::memcmp(file.data(), "ECLW", 4) != 0)
        throw std::runtime_error("invalid ECW header");
    const u32 hdr2 = rd32(8);
    const u32 hdr3 = rd32(12);
    if (std::size_t(hdr2) + 140 > file.size()
        || std::size_t(hdr3) + 1776 > file.size())
        throw std::runtime_error("truncated ECW tables");

    const u8* hdr = file.data() + hdr2;
    const u8* aux = file.data() + hdr3;
    auto hd32 = [&](u32 index) -> u32 {
        u32 value;
        std::memcpy(&value, hdr + index * 4, 4);
        return value;
    };
    const u32 sampleRate = [&]() {
        u32 value;
        std::memcpy(&value, aux + 0x5F0, 4);
        return value;
    }();
    if (sampleRate >= 2 && sampleRate != 22050)
        throw std::runtime_error("unsupported ECW sample rate");

    struct ChunkDesc { u32 offset, size; };
    // File context dword pairs written by fn_00041950, in allocation order.
    const ChunkDesc desc[11] = {
        {hd32(33), hd32(34)}, // chunk 0: sample data
        {hd32(20), hd32(21)}, // chunk 1
        {hd32(23), hd32(24)}, // chunk 2
        {hd32(26), hd32(27)}, // chunk 3
        {hd32(29), hd32(30)}, // chunk 4
        {hd32(1), hd32(2)},   // chunk 5
        {hd32(7), hd32(8)},   // chunk 6
        {hd32(4), hd32(5)},   // chunk 7
        {hd32(10), hd32(11)}, // chunk 8
        {hd32(13), hd32(14)}, // chunk 9
        {hd32(16), hd32(17)}, // chunk 10
    };

    // Equivalent of the 152-byte file context: first IFB pointer/loaded flag,
    // then 12 (pointer, page count) pairs at +8..+0x68.
    const u32 fc = mem.alloc(152);
    w32(fc + 4, 1);
    for (u32 i = 0; i < 11; ++i) {
        const ChunkDesc& d = desc[i];
        if (d.size == 0)
            continue;
        if (std::size_t(d.offset) > file.size()
            || d.size > file.size() - d.offset)
            throw std::runtime_error("truncated ECW chunk");
        const u32 ptr = mem.alloc(d.size);
        std::memcpy(mem.raw(ptr), file.data() + d.offset, d.size);
        w32(fc + 8 + i * 8, ptr);
        w32(fc + 12 + i * 8, (d.size >> 12) + ((d.size & 0xFFF) != 0));
    }

    // fn_00041950 allocates a scratch buffer of 2*(chunk10_size/10) bytes;
    // it is not loaded from the bank.
    if (desc[10].size != 0) {
        const u32 extraSize = 2 * (desc[10].size / 10);
        const u32 ptr = mem.alloc(extraSize);
        w32(fc + 8 + 11 * 8, ptr);
        w32(fc + 12 + 11 * 8, (extraSize >> 12) + ((extraSize & 0xFFF) != 0));
    }

    fileConfig = mem.alloc(96);
    std::memcpy(mem.raw(fileConfig), mem.raw(fc + 8), 96);
}

void Engine::initState()
{
    state = mem.alloc(kStateSize);
    w32(state + 0x00, 48);
    w32(state + 0x04, kVoiceCount);
    w32(state + 0x08, kVoiceCount);
    for (u32 i = 0; i < 12; ++i) {
        w32(state + 0x14 + i * 4, 0); // not contiguous but harmless
    }
    defaultDataEntry = mem.alloc(0x10);
}

void Engine::initRenderer()
{
    renderer = mem.alloc(kRendererSize);
    w32(renderer + kRendererState, state);

    const u32 workArray = mem.alloc(kVoiceCount * 64);
    w32(renderer + kRendererWorkArray, workArray);
    w32(renderer + kRendererWorkArray2, workArray);

    w32(renderer + kRendererVoiceCount, kVoiceCount);
    w32(renderer + kRendererFlagsPtr, renderer + kRendererFlags);
    w32(renderer + kRendererReverb, renderer + kRendererReverbBase);
    w32(renderer + kRendererChorus, renderer + kRendererChorusBase);
    w32(renderer + kRendererSpatial1, renderer + kRendererSpatial1Base);
    w32(renderer + kRendererSpatial2, renderer + kRendererSpatial2Base);
    w32(state + kStateRenderer, renderer);

    // fn_0004c9d0: reset every 64-byte per-voice work state.
    zero(workArray, kVoiceCount * 64);
    for (u32 i = 0; i < kVoiceCount; ++i) {
        const u32 w = workPtr(i);
        w32(w + kWorkFlags, 514);
        w32(w + kWorkSample, r32(state + kStateChunk0));
        w32(w + 0x08, 32);
        w32(w + 0x0C, 48);
        w32(w + 0x10, 0);
        w32(w + kWorkPos, 0x20000);
        w32(w + kWorkLoopPtr, r32(state + kStateChunk0) + 4);
        w32(w + kWorkLoopLen2, 16);
    }
}

int Engine::fn_4f750()
{
    int result = 0;
    for (u32 ch = 0; ch < kChannelCount; ++ch) {
        const u32 channel = channelPtr(ch);
        result = fn_4f930(r8(channel + kChannelProgram), r8(channel + kChannelBank), 1);
    }
    return result;
}

void Engine::initChannelsAndVoices()
{
    for (u32 i = 0; i < kChannelCount; ++i) {
        const u32 channel = mem.alloc(kChannelSize);
        fn_407b0(channel);
        w32(state + kStateChannels + i * 4, channel);
    }

    voices = mem.alloc(kVoiceCount * kVoiceSize);
    w32(state + kStateVoices, voices);
    for (u32 i = 0; i < kVoiceCount; ++i) {
        const u32 voice = voicePtr(i);
        w32(voice + kVoiceState, state);
        w32(voice + kVoiceIndex, i);
        w32(voice + kVoiceNext, kInvalidIndex);
        w32(voice + 0x1E, 0);
        fn_51860(voice);
    }
}

void Engine::initEffects()
{
    const u32 reverb = r32(renderer + kRendererReverb);
    const u32 chorus = r32(renderer + kRendererChorus);
    const u32 spatial1 = r32(renderer + kRendererSpatial1);
    const u32 spatial2 = r32(renderer + kRendererSpatial2);
    zero(reverb, 0x1582C);
    // fn_00040a70 (chorus state)
    for (u32 i = 0; i < 512; ++i) {
        wi32(chorus + i * 8, 0);
        wi32(chorus + i * 8 + 4, 0);
        wi32(chorus + 4096 + i * 4, 0);
    }
    wi32(chorus + 1536 * 4, 0);
    wi32(chorus + 1537 * 4, -16);
    wi32(chorus + 1538 * 4, 1);
    wi32(chorus + 1539 * 4, 1);
    wi32(chorus + 1540 * 4, 1);
    // fn_00040cb0 (spatializer mode 1 state)
    for (u32 i = 0; i < 512; ++i) {
        wi32(spatial1 + i * 4, 0);
        wi32(spatial1 + 512 * 4 + i * 4, 0);
    }
    // fn_00061210 (spatializer mode 2 state)
    zero(spatial2, 0x154);
}

void Engine::fn_4ec60(u32 cfg)
{
    // Copy the 12 (pointer, pages) pairs from the ECW file context into the
    // scattered engine-state slots.
    constexpr u32 kDest[24] = {
        0x3C, 0xC0, 0x2C, 0xB0, 0x30, 0xB4, 0x34, 0xB8,
        0x38, 0xBC, 0x20, 0xA4, 0x1C, 0xA0, 0x28, 0xAC,
        0x24, 0xA8, 0x18, 0x9C, 0x14, 0x98, 0x40, 0xC4,
    };
    for (u32 i = 0; i < 24; ++i)
        w32(state + kDest[i], r32(cfg + i * 4));
    fn_4f710();
    fn_4fc10(-1);
    initEffects();
}

// ---- small helpers ported from the VxD ----

void Engine::fn_42190(u32 a1)
{
    w32(a1 + 0, 0);
    w32(a1 + 4, 0);
    w32(a1 + 8, 0);
    w8(a1 + 12, 7);
    w16(a1 + 13, static_cast<u16>(-536));
    w16(a1 + 15, 0);
}

void Engine::fn_421b0(u32 voice, u32 env, u32 sample)
{
    const u32 st = r32(voice + kVoiceState);
    const u32 channel = r32(st + kStateCurrentChannel);
    const u16 v3 = r16(env + 13);
    w32(env + 4, 0);
    const i32 v4 = static_cast<i32>(r8(sample + 2)) * static_cast<i32>(v3);
    w32(env + 8, static_cast<u32>(v4));
    i32 v5 = sar32(-(static_cast<i32>(r8(sample + 11))
                     * static_cast<i32>(ri16(st + kStateCurrentVelocity))), 7)
           + static_cast<i32>(r8(channel + 0x49))
           + static_cast<i32>(r8(sample + 1)) - 64;
    const i16 v5s = static_cast<i16>(v5);
    if (v5s > 0) {
        const i16 level = v5s > 100 ? static_cast<i16>(100) : v5s;
        const i32 divisor = static_cast<i16>(tables::kRpnScale[static_cast<u16>(level)]);
        w32(env + 0, static_cast<u32>(v4 / divisor + 1));
    } else {
        w32(env + 4, static_cast<u32>(v4));
        w32(env + 0, 1);
    }
    w8(env + 12, 0);
    const i32 noteDiff = 0x42 - static_cast<i32>(r32(st + kStateCurrentNote));
    w16(env + 15, static_cast<u16>(sar32(noteDiff * static_cast<i32>(ri8(sample + 12)), 6)));
}

void Engine::fn_42260(u32 env, u32 sample, u32 header)
{
    (void)sample;
    const u32 v3 = (static_cast<u32>(r8(header + 1)) & 0x7F) + 1;
    w16(env + 21, static_cast<u16>(v3));
    const u32 v4 = r16(env + 13);
    w32(env + 17, 127 * v4 / v3);
    w32(env + 25, r32(header + 8));
    w32(env + 29, r32(header + 12));
    w16(env + 23, 0);
}

void Engine::fn_422b0(u32 voice, u32 env)
{
    if (r8(env + 12) == 0)
        return;
    const u32 v3 = r16(env + 21);
    i32 v4 = static_cast<i32>(v3)
           - static_cast<i32>(r32(env + 4) / r32(env + 17)) - 1;
    if (v4 < 0)
        v4 = 0;
    else if (static_cast<u32>(v4) > v3 - 1)
        v4 = static_cast<i32>(v3 - 1);
    if (static_cast<u16>(v4) != r16(env + 23)) {
        const u32 st = r32(voice + kVoiceState);
        const u32 rend = r32(st + kStateRenderer);
        const u32 work = r32(rend + kRendererWorkArray2)
                       + (r32(voice + kVoiceIndex) << 6);
        const u32 v7 = r32(env + 25);
        const u32 v8 = (r32(env + 29) - v7) >> 3;
        const u32 base = r32(st + kStateChunk0);
        w32(work + kWorkLoopPtr, base + static_cast<u32>(v4) * v8 + (v7 >> 3));
        w32(work + kWorkLoopLen2, v8 << 3);
        w16(env + 23, static_cast<u16>(v4));
    }
}

void Engine::fn_42330(u32 voice, u32 env, u32 sample)
{
    switch (r8(env + 12)) {
    case 0:
        w32(env + 8, static_cast<u32>(r8(sample + 4)) * r16(env + 13));
        fn_42540(env, static_cast<i16>(r16(env + 15) + r8(sample + 3)));
        w8(env + 12, 1);
        break;
    case 1:
        w32(env + 8, static_cast<u32>(r8(sample + 6)) * r16(env + 13));
        fn_42540(env, static_cast<i16>(r16(env + 15) + r8(sample + 5)));
        w8(env + 12, 2);
        break;
    case 2:
        w32(env + 8, static_cast<u32>(r8(sample + 8)) * r16(env + 13));
        fn_42540(env, static_cast<i16>(r16(env + 15) + r8(sample + 7)));
        w8(env + 12, 3);
        break;
    case 3: {
        const u8 mode = r8(sample + 13);
        if (mode == 1) {
            fn_42490(voice, env, sample, 0);
        } else if (mode == 2) {
            w32(env + 8, static_cast<u32>(r8(sample + 2)) * r16(env + 13));
            fn_42540(env, static_cast<i16>(r16(env + 15) + r8(sample + 1)));
            w8(env + 12, 0);
        } else {
            const u32 v7 = r32(env + 4);
            w32(env + 0, 0);
            w32(env + 8, v7);
            w8(env + 12, 4);
        }
        break;
    }
    case 5:
        w32(env + 8, 0);
        w32(env + 0, kInvalidIndex);
        w8(env + 12, 6);
        break;
    case 6:
        w8(env + 12, 7);
        break;
    default:
        break;
    }
}

void Engine::fn_42490(u32 voice, u32 env, u32 sample, u32 velocity)
{
    const u32 st = r32(voice + kVoiceState);
    const u32 channel = r32(st + kStateCurrentChannel);
    i32 v = static_cast<i32>(
                static_cast<i16>(
                    -(static_cast<i32>(ri8(sample + 0))
                      * static_cast<i32>(velocity & 0xFF))
                    >> 7))
          + static_cast<i32>(r8(channel + 0x48))
          + static_cast<i32>(r8(sample + 9)) - 64;
    if (v <= 0)
        v = 1;
    else if (v > 100)
        v = 100;
    const i32 divisor = static_cast<i16>(tables::kRpnScale[v]);
    const i32 base = ri32(env + 4);
    i32 quotient = base / divisor;
    i32 result = -quotient;
    i32 newBase = 0;
    if (quotient == 0) {
        result = 1;
        newBase = divisor + base;
    }
    w32(env + 8, static_cast<u32>(newBase));
    w32(env + 0, static_cast<u32>(result));
    w8(env + 12, 5);
}

void Engine::fn_42470(u32 voice, u32 env, u32 sample, u32 velocity)
{
    if (r8(sample + 13) != 1)
        fn_42490(voice, env, sample, velocity);
}

void Engine::fn_42540(u32 env, i16 value)
{
    u32 v3 = r32(env + 8);
    const u32 v4 = r32(env + 4);
    if (value > 0) {
        i16 v2 = value;
        if (v2 > 100)
            v2 = 100;
        const i32 divisor = static_cast<i16>(tables::kRpnScale[v2]);
        i32 result = (static_cast<i32>(v3) - static_cast<i32>(v4)) / divisor;
        if (result == 0) {
            result = 1;
            v3 = static_cast<u32>(divisor) + v4;
        }
        w32(env + 0, static_cast<u32>(result));
        w32(env + 8, v3);
    } else {
        const i32 result = static_cast<i32>(v3) - static_cast<i32>(v4);
        if (v3 == v4 && r8(env + 12) != 4) {
            w32(env + 0, 1);
            w32(env + 8, v3);
            return;
        }
        w32(env + 0, static_cast<u32>(result));
        w32(env + 8, v3);
    }
}

void Engine::fn_425b0(u32 vib, u32 sample)
{
    w16(vib + 0, static_cast<u16>(r8(sample + 3) << 9));
    w16(vib + 2, tables::kPitchScale[r8(sample + 1)]);
    w16(vib + 6, 0);
    const i16 v3 = static_cast<i16>(r8(sample + 0) << 7);
    w16(vib + 10, static_cast<u16>(v3));
    i16 v4 = static_cast<i16>(tables::kRpnScale[r8(sample + 2)]);
    if (v4 == 0)
        v4 = 1;
    w16(vib + 8, static_cast<u16>(v3 / v4));
}

void Engine::fn_42610(u32 vib, i16 arg)
{
    w16(vib + 6, static_cast<u16>(r16(vib + 6) + r16(vib + 8)));
    if (static_cast<i16>(r16(vib + 6)) > static_cast<i16>(r16(vib + 10)))
        w16(vib + 6, r16(vib + 10));
    const u16 v4 = r16(vib + 0);
    const u16 v5 = static_cast<u16>(v4 + r16(vib + 2));
    w16(vib + 0, v5);
    if (((v4 >> 8) & 0xFF) != ((v5 >> 8) & 0xFF)) {
        const i32 value = static_cast<i32>(arg)
                        + (static_cast<i16>(r16(vib + 6)) >> 7);
        const i32 scale = tables::kSine8[(v5 >> 8) & 0xFF];
        w16(vib + 4, static_cast<u16>(value * scale));
    }
}

i16 Engine::fn_426a0(u32 bitmap, i16 value)
{
    if (static_cast<i16>(value + 1) >= 128)
        return 128;
    const i32 v2 = static_cast<i16>(value + 1);
    u32 group = static_cast<u32>(v2 >> 5);
    const u32 mask = (1u << (v2 & 0x1F)) - 1u;
    u32 v7 = r32(bitmap + group * 4) & ~mask;
    if (v7 == 0) {
        if (++group >= 4)
            return 128;
        for (;;) {
            v7 = r32(bitmap + group * 4);
            if (v7 != 0)
                break;
            if (++group >= 4)
                return 128;
        }
    }
    return static_cast<i16>(__builtin_ctz(v7) + 32 * static_cast<i32>(group));
}

void Engine::fn_42720(u32 src, u32 dst)
{
    w32(dst + 0, r32(src + 0));
    w32(dst + 4, r32(src + 4));
    w32(dst + 8, r32(src + 8));
    w32(dst + 12, r32(src + 12));
}

void Engine::fn_408e0(u32 channel, u8 cc)
{
    if (cc == 101 || cc == 100) {
        if (r8(channel + 0x65) == 0) {
            const u8 msb = r8(channel + 0x64);
            if (msb == 0) {
                w32(channel + kChannelDataEntryPtr, channel + kChannelBendRange);
                return;
            }
            if (msb == 1) {
                w32(channel + kChannelDataEntryPtr, channel + kChannelRpnMsb);
                return;
            }
            if (msb == 2) {
                w32(channel + kChannelDataEntryPtr, channel + kChannelRpnLsb);
                return;
            }
        }
        w32(channel + kChannelDataEntryPtr, defaultDataEntry);
    } else if (r8(channel + 0x63) == 1) {
        switch (r8(channel + 0x62)) {
        case 8: w32(channel + kChannelDataEntryPtr, channel + 0x2BD); break;
        case 9: w32(channel + kChannelDataEntryPtr, channel + 0x2BE); break;
        case 0x0A: w32(channel + kChannelDataEntryPtr, channel + 0x2BF); break;
        case 0x20: w32(channel + kChannelDataEntryPtr, channel + 0x2C0); break;
        case 0x21: w32(channel + kChannelDataEntryPtr, channel + 0x2C1); break;
        case 0x63: w32(channel + kChannelDataEntryPtr, channel + 0x2C2); break;
        case 0x64: w32(channel + kChannelDataEntryPtr, channel + 0x2C3); break;
        case 0x66: w32(channel + kChannelDataEntryPtr, channel + 0x2C4); break;
        default: w32(channel + kChannelDataEntryPtr, defaultDataEntry); break;
        }
    }
}

int Engine::fn_4f780(u32 channel)
{
    const u32 instTable = r32(state + kStateChunk9);
    const u32 map2 = r32(state + kStateChunk5);
    const u32 map1 = r32(state + kStateChunk6);
    const u32 inst76 = r32(state + kStateChunk10);
    const u32 loaded = r32(state + kStateChunk11);

    const u32 program = r8(channel + kChannelProgram);
    const u32 bank = r8(channel + kChannelBank);
    const u32 v4 = 23 * static_cast<u32>(
        r16(map1 + 2 * (program + (static_cast<u32>(r16(map2 + 2 * bank)) << 7))));
    const u32 v6 = instTable + v4;
    const bool layered = r8(v6) == 0xFF;
    const u32 outer = layered ? 7u : 1u;
    u32 v8 = v6 + 2;
    for (u32 outerIdx = 0; outerIdx < outer; ++outerIdx) {
        u32 count;
        u32 layerRecord;
        if (layered) {
            const i16 sub = ri16(v8);
            layerRecord = instTable + 23 * static_cast<i32>(sub);
            count = r8(layerRecord);
            if (count == 0) {
                v8 += 3;
                continue;
            }
        } else {
            layerRecord = v6;
            count = r8(v6);
            if (r8(v6 + 1) == 0)
                count = 1;
        }
        if (count == 0) {
            v8 += 3;
            continue;
        }
        for (u32 z = 0; z < count; ++z) {
            const u32 zone = layerRecord + 3 + z * 10;
            const i16 id = ri16(zone);
            const u32 rec = inst76 + 76 * static_cast<i32>(id);
            if (r32(loaded + 4 * static_cast<u32>(static_cast<i32>(id))) != 1) {
                fn_5d740(r16(rec + 11), ri16(rec + 13), 0);
                fn_5d740(r16(rec + 11), ri16(rec + 13), 0x7F);
                w32(loaded + 4 * static_cast<u32>(static_cast<i32>(id)), 1);
            }
        }
        v8 += 3;
    }
    return 1;
}

int Engine::fn_4f710()
{
    for (u32 ch = 0; ch < kChannelCount; ++ch) {
        if (!fn_4f780(channelPtr(ch)))
            return 0;
    }
    return 1;
}

int Engine::fn_4f930(u32 program, u32 bank, int flag)
{
    const u32 instTable = r32(state + kStateChunk9);
    const u32 map2 = r32(state + kStateChunk5);
    const u32 map1 = r32(state + kStateChunk6);
    const u32 inst76 = r32(state + kStateChunk10);
    const u32 loaded = r32(state + kStateChunk11);
    int v27 = 1;
    const u32 v7 = 23 * static_cast<u32>(
        r16(map1 + 2 * (program + (static_cast<u32>(r16(map2 + 2 * bank)) << 7))));
    const u32 v8 = instTable + v7;
    const bool layered = r8(v8) == 0xFF;
    const u32 outer = layered ? 7u : 1u;
    u32 v38 = v8 + 2;
    u32 v35 = outer;
    do {
        u32 v10;
        u32 layerRecord;
        if (layered) {
            const i16 sub = ri16(v38);
            layerRecord = instTable + 23 * static_cast<i32>(sub);
            v10 = r8(layerRecord);
        } else {
            layerRecord = v8;
            v10 = r8(v8);
            if (r8(v8 + 1) == 0)
                v10 = 1;
        }
        if (v10 != 0) {
            u32 v31 = 0;
            u32 v32 = v7;
            u32 v34 = v10;
            do {
                const u32 zone = layered ? (instTable + v31 + 23 * static_cast<i32>(ri16(v38)) + 3)
                                         : (instTable + v32 + 3);
                const i16 id = ri16(zone);
                const u32 savedId = static_cast<u32>(static_cast<i32>(id));
                bool shouldUnload = flag != 0;
                if (v27 != 0) {
                    u32 v33 = 0;
                    bool matched = false;
                    for (; v33 < 16; ++v33) {
                        const u32 channel = r32(state + kStateChannels + 4u * v33);
                        const u32 chProgram = r8(channel + kChannelProgram);
                        const u32 chBank = r8(channel + kChannelBank);
                        const u8 chFirst = r8(instTable + 23 * chProgram);
                        bool channelMatch = false;
                        if (chFirst == 0xFF) {
                            for (u32 i = 0; i < 7; ++i) {
                                const u32 subRec = instTable + 23u * r16(instTable + 23u * chProgram + 2u + 3u * i);
                                if (ri16(subRec + 3) == id || ri16(subRec + 13) == id) {
                                    channelMatch = true;
                                    break;
                                }
                            }
                        } else {
                            const u32 rec17 = instTable + 23u * static_cast<u32>(r16(
                                map1 + 2u * (chProgram + (static_cast<u32>(r16(map2 + 2u * chBank)) << 7))));
                            if (ri16(rec17 + 3) == id || ri16(rec17 + 13) == id)
                                channelMatch = true;
                        }
                        if (channelMatch) {
                            v27 = 0;
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) {
                        const u32 voiceCount = r32(state + kStateVoiceCount);
                        u32 voice = r32(state + kStateVoices);
                        bool used = false;
                        for (u32 v20 = 0; v20 < voiceCount; ++v20, voice += kVoiceSize) {
                            if (r32(voice + kVoiceZone) == zone && r16(voice + 0x10) != 0x8080) {
                                used = true;
                                break;
                            }
                        }
                        if (used)
                            v27 = 0;
                        else
                            shouldUnload = true;
                    }
                }
                if (shouldUnload) {
                    const u32 rec = inst76 + 76u * savedId;
                    if (r32(loaded + 4u * savedId) == 1) {
                        fn_5d740(r16(rec + 11), ri16(rec + 13), 0);
                        fn_5d740(r16(rec + 11), ri16(rec + 13), 0x7F);
                        w32(loaded + 4u * savedId, 0);
                    }
                }
                v31 += 10;
                v32 += 10;
            } while (--v34 != 0);
        }
        v38 += 3;
    } while (--v35 != 0);
    return 0;
}

int Engine::fn_4fc10(int a2)
{
    const u32 instTable = r32(state + kStateChunk9);
    const u32 map2 = r32(state + kStateChunk7);
    const u32 map1 = r32(state + kStateChunk8);
    const u32 inst76 = r32(state + kStateChunk10);
    const u32 loaded = r32(state + kStateChunk11);
    const u32 channel9 = r32(state + kStateChannels + 9 * 4);
    const u32 program = r8(channel9 + kChannelProgram);
    const u32 bank = r8(channel9 + kChannelBank);
    for (u32 note = 0; note < 128; ++note) {
        u32 v4 = 23 * static_cast<u32>(r16(
            map1 + 2 * (note + (static_cast<u32>(r16(map2 + 2 * bank)) << 7))));
        if (r8(instTable + v4) == 0)
            continue;
        u32 v13 = v4;
        u32 count = r8(instTable + v4);
        do {
            const u32 zone = instTable + v4 + 3;
            const i16 id = ri16(zone);
            const u32 rec = inst76 + 76 * static_cast<i32>(id);
            const u32 flagPos = loaded + 4 * static_cast<u32>(static_cast<i32>(id));
            if ((r32(flagPos) == 1 && a2 == 0) || (r32(flagPos) != 1 && a2 != 0)) {
                fn_5d740(r16(rec + 11), ri16(rec + 13), 0);
                fn_5d740(r16(rec + 11), ri16(rec + 13), 0x7F);
                w32(flagPos, a2 != 0 ? 1 : 0);
            }
            v4 = v13 + 10;
            v13 += 10;
        } while (--count != 0);
    }
    (void)program;
    return 1;
}

u32 Engine::fn_5d740(u32 a2, u32 a3, u32 a4)
{
    const u32 map = r32(state + kStateChunk1);
    const u32 keys = r32(state + kStateChunk2);
    const u32 indices = r32(state + kStateChunk3);
    const u32 headers = r32(state + kStateChunk4);

    const i16 signedVelocity = static_cast<i16>(a4);
    const u8 velocity = (signedVelocity < 0 || signedVelocity > 0x7F)
                            ? 0x3C
                            : static_cast<u8>(signedVelocity);
    u16 sample = static_cast<u16>(a2);
    if (sample > 0x190)
        sample = 0;
    u16 key = static_cast<u16>(a3);
    if (key == 0)
        key = 1;

    const u16 first = r16(map + 2 * sample);
    u32 idx = first;
    if (first == 0xFFFF) {
        idx = 0;
    } else {
        u16 k = r16(keys + 2 * first);
        if (k != key) {
            while (k != 0) {
                k = r16(keys + 2 * (++idx));
                if (k == key)
                    break;
            }
            if (k != key)
                idx = first;
        }
    }
    u32 result = headers + 16 * r16(indices + 2 * idx);
    if (velocity > r8(result)) {
        do {
            const u8 next = r8(result + 16);
            result += 16;
            if (velocity <= next)
                break;
        } while (true);
    }
    return result;
}

void Engine::fn_407b0(u32 channel)
{
    for (u32 i = 0; i < 128; ++i)
        w32(channel + kChannelNoteLists + i * 4, kInvalidIndex);
    w32(channel + 640, 0);
    w32(channel + 644, 0);
    fn_40840(channel);
    w8(channel + 698, 2);
    w8(channel + 699, 64);
    w8(channel + 700, 64);
    w8(channel + 714, 127);
    w8(channel + 696, 0);
    w8(channel + 697, 0);
    fn_42680(channel + 664);
    fn_42680(channel + 680);
    fn_42680(channel + 648);
    w32(channel + 719, 0);
}

void Engine::fn_40840(u32 channel)
{
    zero(channel, 0x80);
    w8(channel + 11, 127);
    w8(channel + 101, 127);
    w8(channel + 100, 127);
    w8(channel + 7, 100);
    w8(channel + 10, 64);
    w8(channel + 91, 24);
    w32(channel + kChannelDataEntryPtr, defaultDataEntry);
    w8(channel + 713, 0);
    w16(channel + 715, 0);
    w16(channel + 717, 0);
    w8(channel + 73, 64);
    w8(channel + 72, 64);
    w8(channel + 698, 2);
    std::memset(mem.raw(channel + 699), 64, 10);
}

void Engine::fn_42680(u32 a1)
{
    w32(a1 + 0, 0);
    w32(a1 + 4, 0);
    w32(a1 + 8, 0);
    w32(a1 + 12, 0);
}

void Engine::fn_42520(u32 a1)
{
    w32(a1 + 4, 0);
    w32(a1 + 8, 0);
    w32(a1 + 0, kInvalidIndex);
    w8(a1 + 12, 5);
}

// ---- voice/sample mixing primitives ----


inline float f32(u32 bits) noexcept
{
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void Engine::callVoiceFn(u32 fn, u32 voice)
{
    switch (fn) {
    case 0x51800: fn_4caa0(voice); break;
    case 0x51820: fn_51820(voice); break;
    case 0x51830: fn_51830(voice); break;
    case 0x51840: fn_51840(voice); break;
    case 0x51850: fn_51850(voice); break;
    default: break;
    }
}

void Engine::fn_4c9d0()
{
    const u32 workArray = r32(renderer + kRendererWorkArray);
    const u32 count = r32(renderer + kRendererVoiceCount);
    zero(workArray, static_cast<std::size_t>(count) * 64);
    for (u32 i = 0; i < count; ++i)
        fn_4ca10(i);
}

void Engine::fn_4ca10(u32 index)
{
    const u32 work = workPtr(index);
    const u32 sampleBase = r32(r32(renderer + kRendererState) + 0x3C);
    w32(work + 0x04, sampleBase);
    w32(work + 0x08, 32);
    w32(work + 0x0C, 48);
    w32(work + 0x24, sampleBase + 4);
    w32(work + 0x28, 16);
    w32(work + 0x14, 0x20000);
    w32(work + 0x00, 514);
}

void Engine::fn_4ca60(u32 voice)
{
    const u32 work = workPtr(r32(voice + kVoiceIndex));
    const u32 gain = r32(work + 0x18);
    w32(work + 0x1C, 256);
    w32(work + 0x20, static_cast<u32>(sar32(sub32(0x37800000, static_cast<i32>(gain)), 8)));
    u32 flags = r32(work + 0x00);
    flags = (flags & ~0x00000500u) | 0x80000200u;
    w32(work + 0x00, flags);
}

void Engine::fn_4caa0(u32 voice)
{
    const u32 work = workPtr(r32(voice + kVoiceIndex));
    if (ri32(work + 0x18) <= 939524096)
        w32(work + 0x00, r32(work + 0x00) & ~1u);
}

void Engine::fn_4cac0(u32 voice)
{
    const u32 work = workPtr(r32(voice + kVoiceIndex));
    u32 flags = r32(work + 0x00);
    if ((flags & 8u) == 0)
        w32(work + 0x10, 32u * r32(voice + kVoicePitch));
    if (static_cast<i32>(flags) < 0) {
        flags = (flags & ~0x700u) | (static_cast<u32>(r16(voice + kVoicePanBucket)) << 8);
        w32(work + 0x00, flags);
        w32(work + 0x20, static_cast<u32>(sar32(sub32(0x37800000, static_cast<i32>(r32(work + 0x18))), 8)));
        w32(work + 0x1C, 256);
        w16(voice + kVoiceEnvelope, 0);
        return;
    }
    if ((r8(voice + kVoiceEnvelope) & 1u) != 0) {
        const u32 v5 = r32(work + 0x18);
        flags = (flags & ~0x700u) | (static_cast<u32>(r16(voice + kVoicePanBucket)) << 8);
        w32(work + 0x00, flags);
        w32(work + 0x20, static_cast<u32>(sar32(sub32(static_cast<i32>(r32(voice + kVoiceGain)), static_cast<i32>(v5)), 8)));
        w32(work + 0x1C, 256);
        w16(voice + kVoiceEnvelope, 0);
        return;
    }
    w32(work + 0x1C, 256);
    w32(work + 0x20, 0);
    w16(voice + kVoiceEnvelope, 0);
}

void Engine::fn_4cb50(u32 voice)
{
    const u32 work = workPtr(r32(voice + kVoiceIndex));
    w32(work + 0x18, r32(voice + kVoiceGain));
    w32(work + 0x20, 0);
    w32(work + 0x1C, 256);
    w32(work + 0x10, 32u * r32(voice + kVoicePitch));
    const u32 sample = r32(voice + kVoiceSampleHeader);
    const u32 statePtr = r32(renderer + kRendererState);
    u32 v3 = r32(sample + 4) >> 4;
    w32(work + 0x04, r32(statePtr + 0x3C) + 2u * v3);
    v3 <<= 4;
    w32(work + 0x08, sub32(r32(sample + 8), static_cast<i32>(v3)));
    w32(work + 0x0C, sub32(r32(sample + 12), static_cast<i32>(v3)));
    const u32 v4 = static_cast<u32>(r32(sample + 4) + static_cast<u32>(0xFFFFFu * v3));
    w32(work + 0x14, v4 << 12);
    u32 flags = static_cast<u32>(r16(voice + kVoicePanBucket)) << 8;
    w32(work + 0x00, flags);
    const u32 mode = r32(voice + kVoiceMode);
    if (mode == 7) {
        flags &= 0xFFFFFFF5u;
        w32(work + 0x00, flags);
    } else if (mode != 0) {
        flags = (flags & 0xFFFFFFF7u) | 2u;
        w32(work + 0x00, flags);
    } else {
        flags &= 0xFFFFFFFDu;
        w32(work + 0x00, flags);
        if (r32(voice + kVoiceChannel) == r32(statePtr + 0x44 + 9 * 4)) {
            flags |= 8u;
            w32(work + 0x10, 0x10000);
            w32(work + 0x00, flags);
        } else {
            flags &= 0xFFFFFFF7u;
            w32(work + 0x00, flags);
        }
    }
    const u32 v8 = r32(work + 0x08);
    const u32 v9 = r32(work + 0x04);
    w32(work + 0x24, v9 + 2u * (v8 >> 4));
    w32(work + 0x28, sub32(r32(work + 0x0C), static_cast<i32>(v8)));
    w32(work + 0x00, r32(work + 0x00) | 1u);
}

int Engine::fn_3b6e5(u32 out, u32 work)
{
    const u32 samplePtr = r32(work + 0x04);
    const float gain = f32(r32(work + 0x18));
    const u32 index = r32(work + 0x14) >> 16;
    const u32 end = r32(work + 0x0C);
    const i32 count = static_cast<i32>(end >> 4) - static_cast<i32>(index);
    if (count <= 0)
        return 0;
    const u32 base = samplePtr + 2u * index;
    for (i32 i = 0; i < count; ++i) {
        const u32 dst = out + 4u * static_cast<u32>(i);
        const float s = static_cast<float>(ri16(base + 2u * static_cast<u32>(i)));
        wf32(dst, s * gain + rf32(dst));
    }
    return 0;
}

void Engine::fn_3bb60(u32 out, u32 work)
{
    const u32 samplePtr = r32(work + 0x04);
    const float gain = f32(r32(work + 0x18));
    const u32 index = r32(work + 0x14) >> 16;
    const u32 base = samplePtr + 2u * index;
    for (u32 i = 0; i < 256; ++i) {
        const u32 dst = out + 4u * i;
        const float s = static_cast<float>(ri16(base + 2u * i));
        wf32(dst, s * gain + rf32(dst));
    }
    w32(work + 0x14, r32(work + 0x14) + 0x01000000u);
}

void Engine::fn_3bc30(u32 out, u32 work)
{
    u32 pos = r32(work + 0x14);
    const u32 step = r32(work + 0x10);
    const u32 samplePtr = r32(work + 0x04);
    u32 gainBits = r32(work + 0x18);
    const u32 delta = r32(work + 0x20);
    for (u32 i = 0; i < 256; ++i) {
        const u32 index = pos >> 16;
        const u32 frac = (pos >> 12) & 0xFu;
        const float s0 = static_cast<float>(ri16(samplePtr + 2u * index));
        const float s1 = static_cast<float>(ri16(samplePtr + 2u * index + 2));
        const float interp = s0 + (s1 - s0) * tables::kFraction16[frac];
        const u32 dst = out + 4u * i;
        wf32(dst, interp * f32(gainBits) + rf32(dst));
        pos += step;
        gainBits += delta;
    }
    w32(work + 0x14, pos);
    w32(work + 0x18, gainBits);
}

void Engine::fn_398a0(u32 out, u32 work)
{
    u32 pos = r32(work + 0x14);
    const u32 step = r32(work + 0x10);
    const u32 samplePtr = r32(work + 0x04);
    const float gain = f32(r32(work + 0x18));
    for (u32 i = 0; i < 256; ++i) {
        const u32 index = pos >> 16;
        const u32 frac = (pos >> 12) & 0xFu;
        const float s0 = static_cast<float>(ri16(samplePtr + 2u * index));
        const float s1 = static_cast<float>(ri16(samplePtr + 2u * index + 2));
        const float interp = s0 + (s1 - s0) * tables::kFraction16[frac];
        const u32 dst = out + 4u * i;
        wf32(dst, interp * gain + rf32(dst));
        pos += step;
    }
    w32(work + 0x14, pos);
}

int Engine::fn_3b7e5(u32 out, u32 work)
{
    u32 pos = r32(work + 0x14);
    const u32 step = r32(work + 0x10);
    u32 samplePtr = r32(work + 0x04);
    u32 end = r32(work + 0x0C);
    u32 gainBits = r32(work + 0x18);
    const u32 delta = r32(work + 0x20);
    const u32 flags = r32(work + 0x00);
    u32 remaining = 256;

    while (remaining != 0) {
        if (((pos + (step << 3)) >> 12) < end) {
            const u32 gain0 = gainBits;
            for (u32 i = 0; i < 8; ++i) {
                const u32 index = pos >> 16;
                const u32 frac = (pos >> 12) & 0xFu;
                const float s0 = static_cast<float>(ri16(samplePtr + 2u * index));
                const float s1 = static_cast<float>(ri16(samplePtr + 2u * index + 2));
                const float interp = s0 + (s1 - s0) * tables::kFraction16[frac];
                const u32 gainForSample = (i == 0) ? (gain0 + 8u * delta)
                                                   : (gain0 + i * delta);
                const u32 dst = out + 4u * (256u - remaining + i);
                wf32(dst, interp * f32(gainForSample) + rf32(dst));
                pos += step;
            }
            gainBits = gain0 + 8u * delta;
            remaining -= 8;
        } else {
            const u32 base = 256u - remaining;
            for (u32 i = 0; i < 8; ++i) {
                const u32 index = pos >> 16;
                const u32 frac = (pos >> 12) & 0xFu;
                const float s0 = static_cast<float>(ri16(samplePtr + 2u * index));
                const float s1 = static_cast<float>(ri16(samplePtr + 2u * index + 2));
                const float interp = s0 + (s1 - s0) * tables::kFraction16[frac];
                const u32 dst = out + 4u * (base + i);
                wf32(dst, interp * f32(gainBits) + rf32(dst));
                pos += step;
                gainBits += delta;
                w32(work + 0x14, pos);
                w32(work + 0x18, gainBits);
                if ((pos >> 12) >= end) {
                    if ((flags & 2u) == 0)
                        return 0;
                    pos -= end << 12;
                    end = r32(work + 0x28);
                    samplePtr = r32(work + 0x24);
                    w32(work + 0x0C, end);
                    w32(work + 0x04, samplePtr);
                    w32(work + 0x14, pos);
                }
            }
            remaining -= 8;
        }
        w32(work + 0x14, pos);
        w32(work + 0x18, gainBits);
    }
    return 1;
}

u32 Engine::fn_4fde0()
{
    const u32 channel = r32(state + kStateCurrentChannel);
    const u32 instTable = r32(state + kStateChunk9);
    const u32 chunk6 = r32(state + kStateChunk6);
    const u32 chunk5 = r32(state + kStateChunk5);
    const u32 chunk8 = r32(state + kStateChunk8);
    const u32 chunk7 = r32(state + kStateChunk7);
    const u32 program = r8(channel + kChannelProgram);
    const u32 bank = r8(channel + kChannelBank);
    u32 v2;
    if (r32(state + kStateCurrentChannelNo) == 9 || bank == 100) {
        const u32 mapVal = r16(chunk7 + 2u * program);
        const i32 note = ri32(state + kStateCurrentNote);
        if (note >= 0) {
            if (note <= 127)
                v2 = r16(chunk8 + 2u * (static_cast<u32>(note) + (mapVal << 7)));
            else
                v2 = r16(chunk8 + (mapVal << 8) + 254u);
        } else {
            v2 = r16(chunk8 + (mapVal << 8));
        }
    } else {
        v2 = r16(chunk6 + 2u * (program + (static_cast<u32>(r16(chunk5 + 2u * bank)) << 7)));
    }
    u32 result = instTable + 23u * v2;
    if (r8(result) == 0xFF) {
        const u32 value = r8(result + 1) != 0 ? r8(state + kStateCurrentVelocity)
                                               : r8(state + kStateCurrentNote);
        u32 i = 0;
        while (value > r8(result + 4 + 3 * i)) {
            if (++i >= 7)
                return result;
        }
        return instTable + 23u * static_cast<u32>(ri16(result + 4 + 3 * i - 2));
    }
    return result;
}

u32 Engine::fn_50010(u32 note)
{
    const u32 channel = r32(state + kStateCurrentChannel);
    u32 index = r32(channel + kChannelNoteLists + 4u * note);
    while (index != kInvalidIndex) {
        const u32 voice = voicePtr(index);
        index = r32(voice + kVoiceNext);
        fn_520c0(voice);
    }
    return index;
}

u32 Engine::fn_50060()
{
    const u32 count = r32(state + kStateVoiceCount);
    const u32 voicesBase = r32(state + kStateVoices);
    u32 selected = 0;
    i32 v5 = 32640;
    u32 v4 = 0;
    if (count > 0x18) {
        u32 active = 0;
        for (u32 i = 0; i < count; ++i) {
            const u32 voice = voicesBase + i * kVoiceSize;
            const i16 st = ri16(voice + 0x10);
            if (st != static_cast<i16>(0x8080)) {
                const u32 work = workPtr(i);
                const u32 flags = r32(work + 0);
                if ((flags & 1u) != 0 && static_cast<i32>(flags) >= 0) {
                    ++active;
                    if (st <= v5) {
                        if (st == v5) {
                            if (static_cast<u16>(r16(voice + 0x14)) > v4) {
                                v4 = r16(voice + 0x14);
                                selected = voice;
                            }
                        } else {
                            v5 = st;
                            selected = voice;
                        }
                    }
                }
            }
        }
        if (active >= 24 && selected != 0 && ri16(selected + 0x10) == static_cast<i16>(0xE570)) {
            fn_4ca60(selected);
            v5 = 32640;
            v4 = 0;
        }
    }
    const u32 count2 = r32(state + kStateVoiceCount);
    i32 best = 32640;
    u32 bestAge = 0;
    u32 fallback = 0;
    for (u32 i = 0; i < count2; ++i) {
        const u32 voice = voicesBase + i * kVoiceSize;
        const i16 st = ri16(voice + 0x10);
        if (st == static_cast<i16>(0x8080))
            return voice;
        if (st <= best) {
            if (st == best) {
                if (static_cast<u16>(r16(voice + 0x14)) > bestAge) {
                    bestAge = r16(voice + 0x14);
                    fallback = voice;
                }
            } else {
                best = st;
                fallback = voice;
            }
        }
    }
    if (fallback == 0)
        fallback = voicesBase;
    fn_4ca60(fallback);
    return fallback;
}

u32 Engine::fn_501a0(u32 note)
{
    const u32 channel = r32(state + kStateCurrentChannel);
    if (note != 0) {
        const u32 head = r32(channel + kChannelNoteLists + 4u * note);
        u32 voice;
        if (head == kInvalidIndex)
            voice = fn_50060();
        else
            voice = voicePtr(head);
        fn_518c0(voice);
        w8(voice + kVoiceVelocity, r8(state + kStateCurrentVelocity));
        w32(voice + kVoiceChannel, channel);
        w8(voice + kVoiceNote, static_cast<u8>(note));
        fn_518a0(voice);
        w8(voice + kVoiceNote, r8(state + kStateCurrentNote));
        return voice;
    }
    const u32 voice = fn_50060();
    fn_518c0(voice);
    w8(voice + kVoiceVelocity, r8(state + kStateCurrentVelocity));
    w32(voice + kVoiceChannel, channel);
    w8(voice + kVoiceNote, r8(state + kStateCurrentNote));
    fn_518a0(voice);
    return voice;
}

void Engine::fn_4fee0()
{
    const u32 channelNo = r32(state + kStateCurrentChannelNo);
    const u32 channel = r32(state + kStateCurrentChannel);
    const u32 instr = r32(state + kStateCurrentInstrument);
    const u32 note = r8(state + kStateCurrentNote);
    if (channelNo == 9 || r8(channel + kChannelBank) == 100) {
        const u8 mode = r8(instr + 12);
        if (mode != 0) {
            const u32 slot = channel + 0x280 + (mode & 7u);
            fn_50010(r8(slot));
            w8(slot, static_cast<u8>(note));
        } else {
            fn_50010(note);
        }
    }
    const u8 kind = r8(instr + 1);
    switch (kind) {
    case 0: {
        const u32 voice = fn_501a0(0);
        w8(voice + kVoiceField0F, 0);
        fn_51920(voice, instr + 3, 0);
        break;
    }
    case 1: {
        u32 voice = fn_501a0(0);
        w8(voice + kVoiceField0F, 0);
        fn_51920(voice, instr + 3, 0);
        voice = fn_501a0(0);
        w8(voice + kVoiceField0F, 0);
        fn_51920(voice, instr + 13, 0);
        break;
    }
    case 2: {
        const u32 voice = fn_501a0(0);
        w8(voice + kVoiceField0F, 0);
        const u32 zone = static_cast<i32>(ri32(state + kStateCurrentNote)) > static_cast<i32>(r8(instr + 2))
                             ? instr + 13
                             : instr + 3;
        fn_51920(voice, zone, 0);
        break;
    }
    case 3: {
        const u32 voice = fn_501a0(0);
        w8(voice + kVoiceField0F, 0);
        const u32 zone = r8(state + kStateCurrentVelocity) <= r8(instr + 2)
                             ? instr + 3
                             : instr + 13;
        fn_51920(voice, zone, 0);
        break;
    }
    default:
        break;
    }
}

void Engine::fn_4f0f0(u32 channelNo, u32 note, u32 velocity)
{
    w32(state + kStateCurrentChannelNo, channelNo & 0xFFu);
    w32(state + kStateCurrentNote, note & 0xFFu);
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    w32(state + kStateCurrentChannel, channel);
    if (r8(channel + 0x43) < 0x40u) {
        w32(state + kStateCurrentVelocity, velocity & 0xFFu);
    } else {
        if (velocity >= 0x31u)
            w32(state + kStateCurrentVelocity, (velocity & 0xFFu) - 0x22u);
        else
            w32(state + kStateCurrentVelocity, 15u);
    }
    const u32 n = note & 0xFFu;
    const u32 group = n >> 5;
    const u32 bit = 1u << (n & 0x1Fu);
    w32(channel + kChannelActiveBits + 4u * group, r32(channel + kChannelActiveBits + 4u * group) | bit);
    w32(state + kStateCurrentInstrument, fn_4fde0());
    fn_4fee0();
    w32(channel + kChannelReleaseBits + 4u * group,
        r32(channel + kChannelReleaseBits + 4u * group) & ~bit);
}

void Engine::fn_4f1b0(u32 channelNo, u32 note, u32 velocity)
{
    w32(state + kStateCurrentVelocity, velocity & 0xFFu);
    w32(state + kStateCurrentNote, note & 0xFFu);
    w32(state + kStateCurrentChannelNo, channelNo & 0xFFu);
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    w32(state + kStateCurrentChannel, channel);
    w32(state + kStateCurrentInstrument, fn_4fde0());
    const u32 n = note & 0xFFu;
    const u32 group = n >> 5;
    const u32 bit = 1u << (n & 0x1Fu);
    w32(channel + kChannelActiveBits + 4u * group,
        r32(channel + kChannelActiveBits + 4u * group) & ~bit);
    if ((r32(channel + kChannelSostenutoBits + 4u * group) & bit) == 0) {
        if (r8(channel + 0x40) >= 0x40u)
            w32(channel + kChannelReleaseBits + 4u * group,
                r32(channel + kChannelReleaseBits + 4u * group) | bit);
        else
            fn_4f260();
    }
}

void Engine::fn_4f260()
{
    const u32 channel = r32(state + kStateCurrentChannel);
    bool found = false;
    for (u32 v2 = 1; v2 < 9; ++v2) {
        const u32 v5 = r32(channel + 132u + 4u * (v2 - 1u));
        if (v5 != kInvalidIndex) {
            const u32 voice = voicePtr(v5);
            if (r8(voice + kVoiceNote) == r8(state + kStateCurrentNote)
                && r8(voice + kVoiceField0F) == static_cast<u8>(v2)) {
                found = true;
                const i16 nextNote = fn_426a0(channel + kChannelActiveBits, 0);
                if (nextNote > 127) {
                    w8(voice + kVoiceField0E, 0);
                    callVoiceFn(r32(voice + kVoiceStopFn), voice);
                } else {
                    w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(nextNote)));
                    fn_4fee0();
                }
            }
        }
    }
    if (!found) {
        const u32 note = r32(state + kStateCurrentNote);
        u32 index = r32(channel + kChannelNoteLists + 4u * note);
        while (index != kInvalidIndex) {
            const u32 voice = voicePtr(index);
            index = r32(voice + kVoiceNext);
            w8(voice + kVoiceField0E, 0);
            callVoiceFn(r32(voice + kVoiceStopFn), voice);
        }
    }
}

void Engine::fn_4f350(u32 channelNo)
{
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    w32(state + kStateCurrentChannel, channel);
    w32(state + kStateCurrentNote, kInvalidIndex);
    i16 v5 = fn_426a0(channel + kChannelReleaseBits, static_cast<i16>(0xFFFF));
    w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(v5)));
    while (v5 != 128) {
        fn_4f260();
        v5 = fn_426a0(channel + kChannelReleaseBits,
                      static_cast<i16>(r16(state + kStateCurrentNote)));
        w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(v5)));
    }
    fn_42680(channel + kChannelReleaseBits);
}

void Engine::fn_4f3f0(u32 channelNo)
{
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    w32(state + kStateCurrentChannel, channel);
    w32(state + kStateCurrentNote, kInvalidIndex);
    i16 v5 = fn_426a0(channel + kChannelSostenutoBits, static_cast<i16>(0xFFFF));
    w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(v5)));
    while (v5 != 128) {
        const u32 note = r32(state + kStateCurrentNote);
        const u32 group = note >> 5;
        const u32 bit = 1u << (note & 0x1Fu);
        if ((r32(channel + kChannelActiveBits + 4u * group) & bit) == 0) {
            if (r8(channel + 0x40) >= 0x40u)
                w32(channel + kChannelReleaseBits + 4u * group,
                    r32(channel + kChannelReleaseBits + 4u * group) | bit);
            else
                fn_4f260();
        }
        v5 = fn_426a0(channel + kChannelSostenutoBits,
                      static_cast<i16>(r16(state + kStateCurrentNote)));
        w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(v5)));
    }
    fn_42680(channel + kChannelSostenutoBits);
}

void Engine::fn_4f4c0(u32 channelNo)
{
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    w32(state + kStateCurrentChannel, channel);
    fn_42720(channel + kChannelActiveBits, channel + kChannelSostenutoBits);
}

void Engine::fn_4f4f0(u32 channelNo, u32 cc, u32 value)
{
    const u32 ch = channelNo & 0xFFu;
    const u32 ctrl = cc & 0xFFu;
    const u32 val = value & 0xFFu;
    if (ch >= 0x10u || ctrl > 0x7Fu || val > 0x7Fu)
        return;
    const u32 channel = r32(state + kStateChannels + 4u * ch);
    w8(channel + ctrl, static_cast<u8>(val));
    if (ctrl >= 0x40u) {
        if (ctrl >= 0x78u) {
            switch (ctrl) {
            case 0x78: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
                fn_4ee20(static_cast<int>(ch));
                break;
            case 0x79:
                fn_40840(channel);
                break;
            case 0x7B:
                fn_4ee90(static_cast<int>(ch));
                break;
            default:
                break;
            }
        } else if (ctrl == 0x40u) {
            if (val < 0x40u)
                fn_4f350(ch);
        } else if (ctrl == 0x42u) {
            if (val >= 0x40u)
                fn_4f4c0(ch);
            else
                fn_4f3f0(ch);
        } else if (ctrl >= 0x62u && ctrl <= 0x65u) {
            fn_408e0(channel, static_cast<u8>(ctrl));
        }
    } else if (ctrl != 0) {
        switch (ctrl) {
        case 0x20:
            if (val != 0)
                w8(channel + kChannelBank, static_cast<u8>(val));
            break;
        case 0x06: {
            const u32 ptr = r32(channel + kChannelDataEntryPtr);
            w8(ptr, static_cast<u8>(val));
            break;
        }
        case 0x0A: case 0x07: case 0x0B:
            w32(channel + kChannelPendingMask, 0xFFFFFFFFu);
            break;
        default:
            break;
        }
    } else {
        w8(channel + kChannelBank, static_cast<u8>(val));
    }
}

void Engine::fn_4f690(u32 channelNo, u32 lsb, u32 msb)
{
    const u32 channel = r32(state + kStateChannels + 4u * (channelNo & 0xFFu));
    const u32 l = lsb & 0xFFu;
    const u32 m = msb & 0xFFu;
    w16(channel + kChannelBendRaw, static_cast<u16>(l + (m << 7)));
    i32 v7;
    if (m == 127) {
        v7 = static_cast<i32>(r8(channel + kChannelBendRange)) << 8;
    } else {
        v7 = static_cast<i32>(r8(channel + kChannelBendRange))
           * (static_cast<i32>(l >> 5) + 4 * static_cast<i32>(m) - 256);
    }
    w16(channel + kChannelBendOffset, static_cast<u16>(v7));
}

void Engine::fn_4ee20(int channelNo)
{
    if (channelNo == -1) {
        for (int i = 0; i < 16; ++i)
            fn_4ee20(i);
        return;
    }
    const u32 channel = r32(state + kStateChannels + 4u * static_cast<u32>(channelNo));
    for (u32 note = 0; note < 128; ++note) {
        u32 index = r32(channel + kChannelNoteLists + 4u * note);
        while (index != kInvalidIndex) {
            const u32 voice = voicePtr(index);
            index = r32(voice + kVoiceNext);
            fn_52080(voice);
        }
    }
}

void Engine::fn_4ee90(int channelNo)
{
    if (channelNo == -1) {
        for (int i = 0; i < 16; ++i)
            fn_4ee90(i);
        return;
    }
    const u32 ch = static_cast<u32>(channelNo);
    const u32 channel = r32(state + kStateChannels + 4u * ch);
    fn_4f350(ch);
    fn_4f3f0(ch);
    w32(state + kStateCurrentNote, kInvalidIndex);
    i16 note = fn_426a0(channel + kChannelActiveBits, static_cast<i16>(0xFFFF));
    w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(note)));
    while (note != 128) {
        fn_4f1b0(ch, r8(state + kStateCurrentNote), 0);
        note = fn_426a0(channel + kChannelActiveBits,
                        static_cast<i16>(r8(state + kStateCurrentNote)));
        w32(state + kStateCurrentNote, static_cast<u32>(static_cast<i16>(note)));
    }
}

void Engine::fn_4ed70()
{
    fn_4ee20(-1);
    fn_4eda0();
    fn_4f750();
    fn_4fc10(0);
}

void Engine::fn_4eda0()
{
    const u32 rend = r32(state + kStateRenderer);
    const u32 flagsPtr = r32(rend + kRendererFlagsPtr);
    const u32 savedFlags = r32(flagsPtr);
    fn_4c9d0();
    w32(r32(rend + kRendererFlagsPtr), savedFlags);
    for (u32 i = 0; i < kChannelCount; ++i)
        fn_407b0(r32(state + kStateChannels + 4u * i));
    const u32 count = r32(state + kStateVoiceCount);
    for (u32 i = 0; i < count; ++i) {
        const u32 voice = voicePtr(i);
        w32(voice + kVoiceState, state);
        w32(voice + kVoiceNext, kInvalidIndex);
        w32(voice + kVoiceChannel, 0);
        fn_51860(voice);
    }
}

void Engine::fn_4ef40(u32 midi)
{
    const u32 status = midi & 0xF0u;
    const u32 channel = midi & 0x0Fu;
    const u32 d1 = (midi >> 8) & 0xFFu;
    const u32 d2 = (midi >> 16) & 0xFFu;
    switch (status) {
    case 0x80:
        fn_4f1b0(channel, d1, d2);
        break;
    case 0x90:
        if (d2 != 0)
            fn_4f0f0(channel, d1, d2);
        else
            fn_4f1b0(channel, d1, 0);
        break;
    case 0xB0:
        fn_4f4f0(channel, d1, d2);
        break;
    case 0xC0: {
        const u32 ch = r32(state + kStateChannels + 4u * channel);
        w8(ch + kChannelProgram, static_cast<u8>(d1));
        break;
    }
    case 0xD0: {
        const u32 ch = r32(state + kStateChannels + 4u * channel);
        w8(ch + 0x2C9, static_cast<u8>(d1));
        break;
    }
    case 0xE0:
        fn_4f690(channel, d1, d2);
        break;
    default:
        break;
    }
}

void Engine::sendMidi(u32 dword)
{
    fn_4ef40(dword);
}

void Engine::fn_51820(u32 voice)
{
    const i16 v = static_cast<i16>(ri16(voice + 0x12) - 11);
    w16(voice + 0x12, static_cast<u16>(v));
    if (v <= 0)
        fn_51ca0(voice);
}

void Engine::fn_51830(u32 voice)
{
    fn_51ca0(voice);
}

void Engine::fn_51840(u32 voice)
{
    fn_51d30(voice);
}

void Engine::fn_51850(u32 voice)
{
    const u32 instr = r32(voice + 0x26);
    const u32 velocity = r8(voice + kVoiceVelocity);
    fn_42470(voice, voice + 0x6A, instr + 27, velocity);
    fn_42470(voice, voice + 0x8B, instr + 42, velocity);
    fn_42470(voice, voice + 0xAC, instr + 57, velocity);
    w16(voice + 0x10, static_cast<u16>(-6800));
}

void Engine::fn_51860(u32 voice)
{
    w16(voice + 0x10, 0x8080);
    fn_42190(voice + 0x6A);
    fn_42190(voice + 0x8B);
    fn_42190(voice + 0xAC);
    w32(voice + 0x16, 0x51800);
    w32(voice + 0x1A, 0x5D490);
}

void Engine::fn_518a0(u32 voice)
{
    const u32 channel = r32(voice + 0x1E);
    const u32 note = r8(voice + 0x0C);
    const u32 head = channel + kChannelNoteLists + 4u * note;
    w32(voice + kVoiceNext, r32(head));
    w32(head, r32(voice + kVoiceIndex));
}

u32 Engine::fn_518c0(u32 voice)
{
    const u32 channel = r32(voice + 0x1E);
    if (channel == 0)
        return 0;
    u32 link = channel + kChannelNoteLists + 4u * r8(voice + 0x0C);
    u32 result = r32(link);
    if (result == kInvalidIndex)
        return result;
    while (result != r32(voice + kVoiceIndex)) {
        link = voices + 230u * result + 8u;
        result = r32(link);
        if (result == kInvalidIndex)
            return result;
    }
    const u32 next = r32(voice + kVoiceNext);
    w32(link, next);
    w32(voice + kVoiceChannel, 0);
    return next;
}

void Engine::fn_52080(u32 voice)
{
    fn_51860(voice);
    const u8 v2 = r8(voice + 0x0F);
    if (v2 != 0)
        w8(voice + 0x0C, v2);
    fn_518c0(voice);
    fn_4ca60(voice);
    w16(voice + 0x10, 0x8080);
    w16(voice + 0x14, 0);
}

void Engine::fn_520c0(u32 voice)
{
    fn_4ca60(voice);
    fn_42520(voice + 0xAC);
}

u32 Engine::fn_520e0(i16 a1)
{
    if (a1 >= 0) {
        i32 v = a1;
        if (v > 18431)
            v = 18431;
        u32 shift = 0;
        if (v >= 3072) {
            shift = static_cast<u32>(v) / 0xC00u;
            v %= 0xC00;
        }
        return static_cast<u32>(tables::kPitchBendTable[static_cast<u32>(v) >> 1]) << shift;
    }
    i32 v = a1;
    if (v < -18431)
        v = -18431;
    u32 shift = 0;
    if (v < 0) {
        shift = static_cast<u32>((3071 - v) / 3072);
        v += 3072 * static_cast<i32>(shift);
    }
    return static_cast<u32>(tables::kPitchBendTable[static_cast<u32>(v) >> 1]) >> shift;
}

void Engine::fn_51ca0(u32 voice)
{
    const u32 statePtr = r32(voice + 0);
    u32 v2 = r32(voice + 0xAC);
    u32 v4 = static_cast<u32>(add32(static_cast<i32>(v2), static_cast<i32>(r32(voice + 0xB0))));
    w32(voice + 0xB0, v4);
    const u32 v5 = r32(voice + 0xB4);
    if ((static_cast<i32>(v2) < 0) != (static_cast<i32>(v4) > static_cast<i32>(v5))) {
        w32(voice + 0xB0, v5);
        const u32 instr = r32(voice + 0x26);
        fn_42330(voice, voice + 0xAC, instr + 57);
        if (r8(voice + 0xB8) == 1)
            w16(voice + 0x10, 0);
    }
    (void)statePtr;
    fn_4cb50(voice);
    w32(voice + 0x16, 0x51840);
}

void Engine::fn_51d30(u32 voice)
{
    const u32 instr = r32(voice + 0x26);
    const u32 env0 = voice + 0x6A;
    const u32 env1 = voice + 0x8B;
    const u32 env2 = voice + 0xAC;
    if (r8(instr) != 0) {
        const i32 v4 = static_cast<i32>(r32(env0 + 8));
        const i32 v5 = add32(static_cast<i32>(r32(env0 + 0)), static_cast<i32>(r32(env0 + 4)));
        w32(env0 + 4, static_cast<u32>(v5));
        const i32 v7 = static_cast<i32>(r32(env0 + 0));
        if ((v7 < 0) != (v5 > v4)) {
            w32(env0 + 4, static_cast<u32>(v4));
            fn_42330(voice, env0, instr + 27);
        }
    }
    if (r8(voice + 0xE5) == 1) {
        const i32 v7 = static_cast<i32>(r32(env1 + 0));
        const i32 v8 = static_cast<i32>(r32(env1 + 8));
        const i32 v9 = add32(v7, static_cast<i32>(r32(env1 + 4)));
        w32(env1 + 4, static_cast<u32>(v9));
        if ((v7 < 0) != (v9 > v8)) {
            w32(env1 + 4, static_cast<u32>(v8));
            fn_42330(voice, env1, instr + 42);
        }
        fn_422b0(voice, env1);
    }
    const i32 v10 = static_cast<i32>(r32(env2 + 0));
    const i32 v11 = add32(v10, static_cast<i32>(r32(env2 + 4)));
    w32(env2 + 4, static_cast<u32>(v11));
    const i32 v13 = static_cast<i32>(r32(env2 + 8));
    if ((v10 < 0) != (v11 > v13)) {
        w32(env2 + 4, static_cast<u32>(v13));
        if (v13 == 0) {
            const u8 v16 = r8(env2 + 12);
            if (v16 != 6 && v16 != 0)
                w8(env2 + 12, 5);
        }
        fn_42330(voice, env2, instr + 57);
        if (r8(env2 + 12) == 1)
            w16(voice + 0x10, 0);
    }
    const u32 channel = r32(voice + 0x1E);
    fn_42610(voice + 0xCD, static_cast<i16>(r8(channel + 1)));
    fn_51e90(voice, instr);
    fn_4cac0(voice);
    if (r8(env2 + 12) == 7)
        fn_52080(voice);
    u16 v = r16(voice + 0x14);
    if (v != 0xFFFFu) {
        ++v;
        w16(voice + 0x14, v);
    }
}

void Engine::fn_51e90(u32 voice, u32 header)
{
    const i16 v3 = ri16(voice + 0x38);
    const u32 channel = r32(voice + 0x1E);
    i16 v5 = ri16(voice + 0x30);
    if (v3 != 0) {
        v5 = static_cast<i16>(static_cast<i32>(v5) + static_cast<i32>(v3));
        if ((v3 > 0) != (v5 < ri16(voice + 0x36)))
            v5 = ri16(voice + 0x36);
        w16(voice + 0x30, static_cast<u16>(v5));
    }
    i32 v6 = static_cast<i32>(v5) + static_cast<i32>(ri16(channel + 0x2CB));
    const i8 v7 = ri8(header + 1);
    if (v7 != 0)
        v6 = add32(v6, sar32(static_cast<i32>(v7) * static_cast<i32>(ri16(voice + 0xD1)), 10));
    if (ri8(header) != 0) {
        if (r8(voice + 0x76) != 4) {
            const i32 v = sar32(static_cast<i32>(ri8(header)) * sar32(ri32(voice + 0x6E), 8), 8);
            w16(voice + 0x32, static_cast<u16>(v));
        }
        v6 = add32(v6, static_cast<i32>(ri16(voice + 0x32)));
    }
    w32(voice + 0x3A, fn_520e0(static_cast<i16>(v6)));

    i32 v9 = add32(static_cast<i32>(r32(voice + 0x52)),
                   add32(tables::kTuning[r8(channel + 7)], tables::kTuning[r8(channel + 11)]));
    const u32 mask = 1u << r32(voice + 4);
    if ((r32(channel + 0x2CF) & mask) != 0) {
        i32 v10 = static_cast<i32>(ri8(r32(voice + 0x22) + 3));
        if (r8(channel + 10) > 0x40u)
            v10 = 127 - sar32((127 - static_cast<i32>(r8(channel + 10))) * (63 - v10), 6);
        else
            v10 = sar32(static_cast<i32>(r8(channel + 10)) * (v10 + 64), 6);
        w8(voice + 0x68, r8(voice + 0x68) | 1u);
        w16(voice + 0x5A, static_cast<u16>((static_cast<u32>(static_cast<u16>(v10)) + 16u) >> 5));
        w32(channel + 0x2CF, r32(channel + 0x2CF) & ~mask);
    }
    w32(voice + 0x56, static_cast<u32>(v9));
    if (r8(voice + 0xB8) != 4) {
        w8(voice + 0x68, r8(voice + 0x68) | 1u);
        w32(voice + 0x5C, static_cast<u32>(mul32(12, r32(voice + 0xB0))));
    }
    const i32 v12 = add32(static_cast<i32>(r32(voice + 0x5C)), v9);
    if (v12 >= static_cast<i32>(0x37800000)) {
        if (v12 <= static_cast<i32>(0x3F7FF800))
            w32(voice + 0x60, static_cast<u32>(v12));
        else
            w32(voice + 0x60, 0x3F7FF800u);
    } else {
        w32(voice + 0x60, 0x37800000u);
    }
}

void Engine::fn_51920(u32 voice, u32 zone, u32 a3)
{
    const bool retrig = (a3 == 1 && r8(voice + 0x0E) == 1);
    const u32 statePtr = r32(voice + 0);
    const u32 channel = r32(statePtr + kStateCurrentChannel);
    w8(voice + 0x0E, 1);
    w32(voice + 0x22, zone);
    const u32 instrumentIndex = static_cast<u32>(static_cast<i32>(ri16(zone)));
    const u32 inst = r32(statePtr + kStateChunk10) + 76u * instrumentIndex;
    w16(voice + 0x10, 6800);
    w16(voice + 0x14, 0);
    w32(voice + 0x1A, 0x51850);
    w32(voice + 0x26, inst);
    const u8 velocity = r8(voice + 0x0D);
    u8 v10 = velocity;
    u32 sampleHeader;
    if (retrig) {
        v10 = static_cast<u8>(a3);
        sampleHeader = a3;
    } else {
        if (r8(inst) != 0) {
            w16(voice + 0x77, static_cast<u16>(4u * r8(inst + 0x25) * (static_cast<u32>(velocity) + 16256u) - 512u));
            fn_421b0(voice, voice + 0x6A, inst + 0x1B);
        }
        w16(voice + 0xB9, static_cast<u16>(4u * r8(inst + 0x43) * (static_cast<u32>(v10) + 16256u) - 512u));
        fn_421b0(voice, voice + 0xAC, inst + 0x39);
        fn_425b0(voice + 0xCD, inst + 0x48);

        i32 pitchBase;
        const u8 mode = r8(inst + 2);
        const u32 note = r8(voice + 0x0C);
        if (mode == 1) {
            pitchBase = ((static_cast<i32>(ri8(zone + 4)) + 60) << 8) + static_cast<i32>(ri8(zone + 5));
        } else if (mode == 2) {
            pitchBase = ((static_cast<i32>(note) + 2 * static_cast<i32>(ri8(zone + 4)) + 60) << 7)
                      + static_cast<i32>(ri8(zone + 5));
        } else {
            pitchBase = ((static_cast<i32>(note) + static_cast<i32>(ri8(zone + 4))) << 8)
                      + static_cast<i32>(ri8(zone + 5));
        }
        w16(voice + 0x2E, static_cast<u16>(pitchBase));

        u32 key = r16(inst + 13);
        if (key == 0)
            key = 1;
        const i32 velArg = ((static_cast<i32>(static_cast<i16>(r16(voice + 0x2E))) + 128) >> 8)
                         - static_cast<i32>(ri8(inst + 16));
        sampleHeader = fn_5d740(r16(inst + 11), key, static_cast<u32>(velArg));
        w32(voice + 0x2A, sampleHeader);
        if (ri8(sampleHeader + 1) >= 0)
            w32(voice + 0x64, tables::kModTable[r8(sampleHeader + 1) & 7]);
        else
            w32(voice + 0x64, 1);
        w8(voice + 0xE5, 0);
        if (ri8(sampleHeader + 1) < 0) {
            w8(voice + 0xE5, 1);
            w16(voice + 0x98, static_cast<u16>(4u * r8(inst + 0x34) * (static_cast<u32>(v10) + 16256u) - 512u));
            fn_421b0(voice, voice + 0x8B, inst + 0x2A);
            fn_42260(voice + 0x8B, inst + 0x2A, sampleHeader);
        }
    }

    const u8 portamento = static_cast<u8>(r8(channel + 5) >> 1);
    if (retrig && portamento != 0) {
        const i16 v17 = ri16(voice + 0x30);
        w16(voice + 0x34, static_cast<u16>(v17));
        i32 v18 = static_cast<i32>(ri16(sampleHeader + 2))
                + static_cast<i32>(static_cast<i16>(r16(voice + 0x2E))) + 1329;
        w16(voice + 0x36, static_cast<u16>(v18));
        const i32 divisor = static_cast<i16>(tables::kRpnScale[portamento]);
        i32 step = (static_cast<i16>(v18) - static_cast<i32>(v17)) / divisor + 1;
        w16(voice + 0x38, static_cast<u16>(step));
    } else {
        const i32 v19 = static_cast<i32>(ri16(sampleHeader + 2))
                      + static_cast<i32>(static_cast<i16>(r16(voice + 0x2E))) + 1329;
        w16(voice + 0x38, 0);
        w16(voice + 0x30, static_cast<u16>(v19));
    }

    u32 v20 = static_cast<u32>(0x38D40000 + 0x154000 * static_cast<i32>(ri8(zone + 2)));
    const u8 tuneMode = r8(inst + 5);
    const u32 note = r8(voice + 0x0C);
    const u32 threshold = r8(inst + 4);
    if (tuneMode == 1) {
        if (note < threshold) {
            const i32 diff = static_cast<i32>(threshold - note);
            v20 += static_cast<u32>(mul32(mul32(diff, static_cast<i32>(ri8(inst + 3))), static_cast<i32>(0xFFFE3AABu)));
        }
    } else if (tuneMode == 2) {
        if (note > threshold) {
            const i32 diff = static_cast<i32>(note - threshold);
            v20 += static_cast<u32>(mul32(mul32(diff, static_cast<i32>(ri8(inst + 3))), static_cast<i32>(0xFFFE3AABu)));
        }
    }
    w32(voice + 0x52, v20);
    const u32 mask = 1u << r32(voice + 4);
    w32(channel + 0x2CF, r32(channel + 0x2CF) | mask);
    w32(voice + 0x44, 0);
    w32(voice + 0x4E, 0);
    w32(voice + 0x5C, 0);

    fn_51e90(voice, inst);
    if (!retrig) {
        const u8 v23 = r8(zone + 7);
        const u8 v25 = r8(zone + 6);
        if (v23 != 0 || v25 != 0) {
            w32(voice + 0x16, 0x51820);
            w16(voice + 0x12, static_cast<u16>(v23 | (static_cast<u16>(v25) << 8)));
        } else if (r32(statePtr + kStateCurrentChannelNo) == 9
                   || r8(channel + kChannelBank) == 100
                   || ri32(workPtr(r32(voice + 4)) + 0x18) < 981467136) {
            fn_51ca0(voice);
        } else {
            w32(voice + 0x16, 0x51830);
        }
    }
}


// ---- effects and renderer ----

inline float fadd32(float a, float b) noexcept
{
    volatile float r = a + b;
    return r;
}

inline float fsub32(float a, float b) noexcept
{
    volatile float r = a - b;
    return r;
}

inline float fmul32(float a, float b) noexcept
{
    volatile float r = a * b;
    return r;
}

inline i32 f2iRound(float v) noexcept
{
    // The driver's x87 fistp uses the default round-to-nearest-even mode.
    // cvtss2si has the same rounding mode; avoid C++ float->int truncation.
#if defined(__i386__) || defined(__x86_64__)
    i32 result;
    __asm__ __volatile__("cvtss2si %1, %0" : "=r"(result) : "x"(v));
    return result;
#else
    const float rounded = std::nearbyintf(v);
    if (!std::isfinite(rounded) || rounded >= 2147483648.0f
        || rounded < -2147483648.0f) {
        return static_cast<i32>(0x80000000u);
    }
    return static_cast<i32>(rounded);
#endif
}

void Engine::fn_4fd40(u32 dest)
{
    const u32 count = r32(state + 0x08);
    const u32 voicesBase = r32(state + 0x10);
    for (u32 i = 0; i < count; ++i) {
        const u32 voice = voicesBase + 230u * i;
        callVoiceFn(r32(voice + 0x16), voice);
    }
    w32(renderer + kRendererDest, dest);
    fn_3c390();
    const u32 count2 = r32(state + 0x08);
    for (u32 i = 0; i < count2; ++i) {
        const u32 work = workPtr(i);
        u32 flags = r32(work + 0);
        if (((flags & 8u) != 0 || (flags & 2u) == 0) && (flags & 1u) == 0) {
            flags = (flags & 0xFFFFFFF7u) | 2u;
            w32(work + 0, flags);
            fn_52080(voicesBase + 230u * i);
        }
    }
}

void Engine::fn_3c390()
{
    const u32 flagsPtr = r32(renderer + kRendererFlagsPtr);
    const u32 workArray = r32(renderer + kRendererWorkArray);
    const u32 panBuf = renderer + kRendererPanBuf;
    const u32 mixOut = renderer + kRendererMixOut;
    const u32 mixCopy = renderer + kRendererMixCopy;

    zero(panBuf, 0x1400);
    bool lastActive = false;
    const u32 voiceCount = r32(renderer + kRendererVoiceCount);
    for (u32 vi = 0; vi < voiceCount; ++vi) {
        const u32 work = workArray + 64u * vi;
        u32 flags = r32(work + 0);
        if ((flags & 1u) == 0)
            goto tail;
        {
            u32 counter = r32(work + 0x1C);
            u32 gainDelta = r32(work + 0x20);
            if (counter == 0) {
                w32(work + 0x20, 0);
                gainDelta = 0;
            }
            const u32 out = panBuf + 4u * (flags & 0x700u);
            const u32 gain = r32(work + 0x18);
            bool kill = false;
            bool process = false;
            if (static_cast<i32>(gain) <= 0x3a800000) {
                if ((flags & 0x80000000u) != 0) {
                    kill = true;
                } else if (static_cast<i32>(gainDelta) < 0) {
                    kill = true;
                } else if (static_cast<i32>(gainDelta) > 0) {
                    process = true;
                } else {
                    const u32 newPos = r32(work + 0x14) + (r32(work + 0x10) << 8);
                    const u32 end = r32(work + 0x0C);
                    if ((newPos >> 12) < end) {
                        // silent, no active ramp: only the counter path below
                        goto no_process;
                    }
                    if ((flags & 2u) == 0 || (flags & 8u) != 0) {
                        kill = true;
                    } else {
                        u32 p = newPos - (end << 12);
                        const u32 newEnd = r32(work + 0x28);
                        w32(work + 0x0C, newEnd);
                        w32(work + 0x04, r32(work + 0x24));
                        u32 rem = p >> 12;
                        if (rem < newEnd) {
                            w32(work + 0x14, p);
                        } else {
                            do {
                                p -= newEnd << 12;
                                rem -= newEnd;
                            } while (rem >= newEnd);
                            w32(work + 0x14, p);
                        }
                        goto no_process;
                    }
                }
            } else {
                process = true;
            }

            if (kill) {
                w32(work + 0x00, gainDelta & ~1u);
                w32(work + 0x18, 0x3a800000u);
                goto tail;
            }
            if (!process)
                goto tail;

            w32(work + 0x1C, counter - 0x100u);
            const u32 newPos = r32(work + 0x14) + (r32(work + 0x10) << 8);
            const u32 end = r32(work + 0x0C);
            lastActive = true;
            if ((newPos >> 12) < end) {
                if ((flags & 8u) != 0) {
                    fn_3bb60(out, work);
                } else if (static_cast<i32>(gainDelta) != 0) {
                    fn_3bc30(out, work);
                } else {
                    fn_398a0(out, work);
                }
            } else {
                if ((flags & 8u) != 0) {
                    fn_3b6e5(out, work);
                    kill = true;
                } else {
                    if (fn_3b7e5(out, work) == 0)
                        kill = true;
                    else
                        goto tail;
                }
                if (kill) {
                    w32(work + 0x00, r32(work + 0x00) & ~1u);
                    w32(work + 0x18, 0x3a800000u);
                }
            }
            goto tail;
        }
    no_process:
        {
            flags = r32(work + 0x00);
            const u32 counter = r32(work + 0x1C);
            if ((flags & 8u) == 0 && counter >= 0x100u) {
                const u32 ecx = counter - 0x100u;
                const u32 ebx = r32(work + 0x20) << 8;
                w32(work + 0x1C, ecx);
                w32(work + 0x18, add32(static_cast<i32>(r32(work + 0x18)), static_cast<i32>(ebx)));
            }
        }
    tail:
        {
            const u32 pos = r32(work + 0x14);
            const u32 end = r32(work + 0x0C);
            u32 v = pos >> 12;
            u32 frac = pos & 0xFFFFu;
            v &= 0xFFFF0u;
            w32(work + 0x0C, static_cast<u32>(sub32(static_cast<i32>(end), static_cast<i32>(v))));
            w32(work + 0x04, r32(work + 0x04) + (v >> 3));
            w32(work + 0x14, frac);
        }
    }

    if (!lastActive) {
        zero(mixOut, 0x1000);
    } else {
        for (u32 idx = 0; idx < 256; ++idx) {
            const u32 b = panBuf + 4u * idx;
            const float b0 = rf32(b);
            const float b1 = rf32(b + 0x400);
            const float b2 = rf32(b + 0x800);
            const float b3 = rf32(b + 0xC00);
            const float b4 = rf32(b + 0x1000);
            float l = fmul32(b3, 0.5f);
            l = fadd32(l, b1);
            l = fadd32(l, b2);
            l = fadd32(l, b0);
            float r = fmul32(b1, 0.5f);
            r = fadd32(r, b3);
            r = fadd32(r, b2);
            r = fadd32(r, b4);
            wi32(mixOut + 8u * idx, f2iRound(l));
            wi32(mixOut + 8u * idx + 4u, f2iRound(r));
        }
        const u32 flags = r32(flagsPtr);
        if (flags != 0)
            std::memcpy(mem.raw(mixCopy), mem.raw(mixOut), 0x800);
    }

    const u32 flags = r32(flagsPtr);
    // Fix for issue #3: preserve the intended effect chain instead of the
    // original VxD's clobbered-EAX priority bug. In the original 3c390,
    // fn_40ad0/fn_4e040 reused the caller's stack argument slots and left EAX
    // holding only the chorus bit after 40ad0 and 0xB3 after 4e040, so chorus
    // suppressed reverb and spatializer and reverb suppressed spatializer.
    // Apply each enabled effect independently using the preserved flags word.
    if ((flags & 0x300u) != 0)
        fn_40ad0(r32(renderer + kRendererChorus), mixOut, flags);
    if ((flags & 0x30000u) != 0)
        fn_4e040(r32(renderer + kRendererReverb), mixOut, flags);
    const u32 spatial = flags & 3u;
    if (spatial == 1)
        fn_40cd0(r32(renderer + kRendererSpatial1), mixOut);
    else if (spatial == 2)
        fn_61220(r32(renderer + kRendererSpatial2), mixOut);

    fn_3cc80(r32(renderer + kRendererDest), mixOut);
}

void Engine::fn_3cc80(u32 dest, u32 src)
{
    for (u32 i = 0; i < 512; ++i) {
        i32 v = ri32(src + 4u * i);
        if (v < -32768)
            v = -32768;
        else if (v > 32767)
            v = 32767;
        w16(dest + 2u * i, static_cast<u16>(static_cast<i16>(v)));
    }
}

void Engine::fn_40cd0(u32 stateBase, u32 mix)
{
    for (u32 i = 0; i < 256; ++i) {
        const u32 off = 8u * i;
        const i32 v4 = ri32(mix + off);
        const i32 v5 = add32(ri32(stateBase + off),
                             sar32(sub32(ri32(stateBase + off + 2048), v4), 1));
        wi32(stateBase + off, v4);
        wi32(stateBase + off + 2048, v5);
        wi32(mix + off, v5);
        const i32 v6 = add32(ri32(stateBase + off + 4),
                             sar32(add32(ri32(stateBase + off + 2052), ri32(mix + off + 4)), 1));
        const i32 v7 = sub32(0, v6);
        wi32(stateBase + off + 4, ri32(mix + off + 4));
        wi32(stateBase + off + 2052, v7);
        wi32(mix + off + 4, v7);
    }
}

void Engine::fn_40ad0(u32 stateBase, u32 mix, u32 flags)
{
    const u32 dry = mix + 0x800;
    const bool half = (flags & 0x100u) != 0;
    for (u32 i = 0; i < 256; ++i) {
        const u32 two = 2u * i;
        wi32(stateBase + 4u * (512u + two), ri32(stateBase + 4u * (1024u + two)));
        wi32(stateBase + 4u * (513u + two), ri32(stateBase + 4u * (1025u + two)));
        wi32(stateBase + 4u * (1024u + two), ri32(dry + 4u * two));
        wi32(stateBase + 4u * (1025u + two), ri32(dry + 4u * (two + 1u)));

        const i32 phase = ri32(stateBase + 4u * 1536u);
        const i32 delay = ri32(stateBase + 4u * 1537u);
        const i32 idx9 = static_cast<i32>(2u * (static_cast<i32>(i) - delay) + 254);
        const i32 a0 = ri32(stateBase + 4u * static_cast<u32>(idx9));
        const i32 a2 = ri32(stateBase + 4u * static_cast<u32>(idx9 + 2));
        const i32 scale = 511 - (static_cast<i32>(phase) & 0x1FF);
        const i32 v10 = add32(add32(a0, sar32(mul32(sub32(a2, a0), scale), 9)),
                              ri32(mix + 4u * two));
        wi32(mix + 4u * two, half ? sar32(v10, 1) : v10);

        const i32 idx11 = static_cast<i32>(2u * (static_cast<i32>(i) + delay) + 256);
        const i32 b1 = ri32(stateBase + 4u * static_cast<u32>(idx11 + 1));
        const i32 b3 = ri32(stateBase + 4u * static_cast<u32>(idx11 + 3));
        const i32 v12 = add32(add32(b1, sar32(mul32(static_cast<i32>(phase) & 0x1FF, sub32(b3, b1)), 9)),
                              ri32(mix + 4u * (two + 1u)));
        wi32(mix + 4u * (two + 1u), half ? sar32(v12, 1) : v12);

        wi32(stateBase + 4u * 1536u, add32(phase, ri32(stateBase + 4u * 1538u)));
        wi32(stateBase + 4u * two, ri32(stateBase + 4u * (512u + two)));
        wi32(stateBase + 4u * (two + 1u), ri32(stateBase + 4u * (513u + two)));
    }
    const i32 v14 = ri32(stateBase + 4u * 1539u);
    const i32 v15 = ri32(stateBase + 4u * 1536u);
    wi32(stateBase + 4u * 1539u, v14 == 0 ? 1 : 0);
    if ((static_cast<u32>(v15) & 0xFFFFC000u) != 0) {
        if (ri32(stateBase + 4u * 1540u) != 0) {
            wi32(stateBase + 4u * 1538u, -1);
            wi32(stateBase + 4u * 1536u, sub32(v15, 1));
            wi32(stateBase + 4u * 1540u, 0);
        } else {
            wi32(stateBase + 4u * 1536u, add32(v15, 1));
            wi32(stateBase + 4u * 1538u, 1);
            wi32(stateBase + 4u * 1540u, 1);
        }
    } else if (v14 == 0) {
        wi32(stateBase + 4u * 1537u,
             add32(ri32(stateBase + 4u * 1537u), ri32(stateBase + 4u * 1538u)));
    }
}

void Engine::fn_61220(u32 stateBase, u32 mix)
{
    i32 v3 = ri32(stateBase + 0);
    u32 v4 = 0;
    do {
        const u32 v5 = 2u * v4;
        v4 += 85;
        const i32 v6 = ri32(mix + 4u * v5);
        const i32 v7 = sub32(ri32(mix + 4u * v5 + 4u), v3);
        const i32 v8 = add32(v3, v6);
        const i32 v9 = add32(v6, ri32(mix + 4u * v5 + 4u));
        wi32(mix + 4u * v5, sub32(v8, sar32(v8, 2)));
        v3 = sar32(v9, 1);
        wi32(mix + 4u * v5 + 4u, sub32(v7, sar32(v7, 2)));
    } while (v4 < 256);
    const i32 v20 = v3;
    for (u32 v18 = 1; v18 < 85; ++v18) {
        i32 v11 = ri32(stateBase + 4u * v18);
        for (u32 v10 = 0; v10 <= 170; v10 += 85) {
            const u32 v12 = 2u * (v10 + v18);
            const i32 v13 = ri32(mix + 4u * v12);
            const i32 v19 = ri32(mix + 4u * v12 + 4u);
            const i32 v14 = sub32(v19, v11);
            const i32 v15 = add32(v11, v13);
            v11 = sar32(add32(v13, v19), 1);
            if (v10 == 170)
                wi32(stateBase + 4u * (v18 - 1u), v11);
            wi32(mix + 4u * v12, sub32(v15, sar32(v15, 2)));
            wi32(mix + 4u * v12 + 4u, sub32(v14, sar32(v14, 2)));
        }
    }
    wi32(stateBase + 4u * 84u, v20);
}

void Engine::fn_4e520(u32 stateBase, u32 mix, u32 delay, u32 selector, u32 channel)
{
    u32 ringSize = 0;
    u32 index = 0;
    u32 bufBase = 0;
    switch (selector) {
    case 0:
        ringSize = 3328;
        index = r32(stateBase + 0x15800);
        bufBase = stateBase + 0xA800;
        break;
    case 1:
        ringSize = 2816;
        index = r32(stateBase + 0x15804);
        bufBase = stateBase + 0xDC00;
        break;
    case 2:
        ringSize = 3072;
        index = r32(stateBase + 0x15808);
        bufBase = stateBase + 0x10800;
        break;
    case 3:
        ringSize = 2048;
        index = r32(stateBase + 0x1580C);
        bufBase = stateBase + 0x13800;
        break;
    default:
        return;
    }
    i32 v8 = static_cast<i32>(index) - static_cast<i32>(delay);
    if (v8 < 0)
        v8 += static_cast<i32>(ringSize);
    if (v8 > static_cast<i32>(ringSize) - 256) {
        u32 result = 0;
        const i32 v13 = (static_cast<i32>(ringSize) - v8) >> 1;
        if (v13 > 0) {
            u32 p = mix + 4u * channel;
            for (; result < static_cast<u32>(v13); ++result) {
                p += 16;
                wi32(p - 16, add32(ri32(p - 16), ri32(bufBase + 4u * (static_cast<u32>(v8) + 2u * result))));
                wi32(p - 8, add32(ri32(p - 8), ri32(bufBase + 4u * (static_cast<u32>(v8) + 2u * result + 1u))));
            }
        }
        if (result < 128) {
            u32 p = mix + 4u * (channel + 4u * result);
            for (; result < 128; ++result) {
                const i32 v17 = ri32(p);
                p += 16;
                const i32 v15 = v8 - static_cast<i32>(ringSize);
                wi32(p - 16, add32(ri32(bufBase + 4u * (2u * result + static_cast<u32>(v15))), v17));
                const i32 v18 = add32(ri32(bufBase + 4u * (2u * result + static_cast<u32>(v15) + 1u)), ri32(p - 8));
                wi32(p - 8, v18);
            }
        }
    } else {
        u32 p = mix + 4u * channel;
        for (u32 result = 0; result < 128; ++result) {
            const i32 v11 = ri32(p);
            p += 16;
            wi32(p - 16, add32(ri32(bufBase + 4u * (static_cast<u32>(v8) + 2u * result)), v11));
            const i32 v12 = add32(ri32(bufBase + 4u * (static_cast<u32>(v8) + 2u * result + 1u)), ri32(p - 8));
            wi32(p - 8, v12);
        }
    }
}

void Engine::fn_4e040(u32 stateBase, u32 mix, u32 flags)
{
    const u32 shift = 6u - ((flags >> 16) & 3u);
    const u32 dry = mix + 0x800;
    for (u32 i = 0; i < 256; ++i) {
        const u32 v4 = (153u + i) & 255u;
        const u32 v50 = (179u + i) & 255u;
        const u32 v47 = (53u + i) & 255u;
        const i32 l = ri32(dry + 8u * i);
        const i32 r = ri32(dry + 8u * i + 4u);
        const i32 v6 = sar32(add32(l, r), static_cast<int>(shift));
        const i32 v7 = add32(add32(sar32(ri32(stateBase + 0x15820), 2), v6), sar32(v6, 3));
        wi32(stateBase + 0x15820, v7);
        wi32(stateBase + 4u * i, v7);

        const i32 v8 = add32(ri32(stateBase + 4u * v4),
                             sar32(sub32(ri32(stateBase + 4u * v4 + 1024u), v7), 1));
        wi32(stateBase + 0x400u + 4u * i, v8);

        const i32 v9 = ri32(stateBase + 0x800u + 4u * i);
        const i32 v10 = add32(ri32(stateBase + 4u * v50 + 1024u),
                              sar32(sub32(ri32(stateBase + 4u * v50 + 2048u), v8), 1));
        wi32(stateBase + 0x800u + 4u * i, v10);

        const i32 diff = sub32(ri32(stateBase + 0xC00u + 4u * i), v10);
        const i32 v11 = sub32(diff, sar32(diff, 2));
        const i32 v13 = add32(v11, v9);
        wi32(stateBase + 0xC00u + 4u * i, v13);

        const i32 v14 = add32(ri32(stateBase + 4u * v47 + 3072u),
                              sar32(sub32(ri32(stateBase + 4u * v47 + 4096u), v13), 1));
        wi32(stateBase + 0x1000u + 4u * i, v14);
        wi32(stateBase + 0x1400u + 4u * i, v14);
    }

    const u32 idx0 = r32(stateBase + 0x15800);
    const u32 idx1 = r32(stateBase + 0x15804);
    const u32 idx2 = r32(stateBase + 0x15808);
    const u32 idx3 = r32(stateBase + 0x1580C);
    const u32 idx4 = r32(stateBase + 0x15810);
    const u32 idx5 = r32(stateBase + 0x15814);
    const u32 idx6 = r32(stateBase + 0x15818);
    const u32 idx7 = r32(stateBase + 0x1581C);

    for (u32 i = 0; i < 256; ++i) {
        const u32 F = stateBase + 0x1400u + 4u * i;
        const i32 v16 = add32(ri32(F),
                              sar32(ri32(stateBase + 0x13800u + 4u * (i + idx3)), 1));
        const u32 v17 = idx4 + 2u * i;
        const i32 v18 = add32(ri32(stateBase + 0x1800u + 4u * v17),
                              sar32(add32(v16, ri32(stateBase + 0x1800u + 4u * v17 + 4u)), 1));
        wi32(stateBase + 0x1800u + 4u * v17, v16);
        const i32 v19 = static_cast<i32>(0u - static_cast<u32>(v18));
        wi32(stateBase + 0x1800u + 4u * v17 + 4u, v19);

        const u32 v20 = stateBase + 0xA800u + 4u * (i + idx0);
        const i32 v21 = ri32(v20);
        wi32(v20, v19);
        const i32 v22 = add32(sar32(sub32(ri32(stateBase + 0x15824), v21), 2), v21);
        wi32(stateBase + 0x15824, v22);
        const i32 v23 = add32(sar32(v22, 5), sar32(add32(v22, sar32(v22, 2)), 1));

        const u32 v24 = idx5 + 2u * i;
        const i32 v25 = add32(ri32(stateBase + 0x2800u + 4u * v24),
                              sar32(sub32(ri32(stateBase + 0x2800u + 4u * v24 + 4u), v23), 1));
        wi32(stateBase + 0x2800u + 4u * v24, v23);
        wi32(stateBase + 0x2800u + 4u * v24 + 4u, v25);

        const u32 v26 = stateBase + 0xDC00u + 4u * (i + idx1);
        const i32 v27 = ri32(v26);
        wi32(v26, v25);
        const i32 v28 = add32(ri32(F), sar32(v27, 1));

        const u32 v29 = idx6 + 2u * i;
        const i32 v30 = add32(ri32(stateBase + 0x5000u + 4u * v29),
                              sar32(add32(v28, ri32(stateBase + 0x5000u + 4u * v29 + 4u)), 1));
        wi32(stateBase + 0x5000u + 4u * v29, v28);
        const i32 v31 = static_cast<i32>(0u - static_cast<u32>(v30));
        wi32(stateBase + 0x5000u + 4u * v29 + 4u, v31);

        const u32 v32 = stateBase + 0x10800u + 4u * (i + idx2);
        const i32 v33 = ri32(v32);
        wi32(v32, v31);
        const i32 v34 = add32(sar32(sub32(ri32(stateBase + 0x15828), v33), 2), v33);
        wi32(stateBase + 0x15828, v34);
        const i32 v35 = add32(sar32(v34, 4), sar32(add32(v34, sar32(v34, 2)), 1));

        const u32 v36 = 2u * i + idx7;
        const i32 v37 = add32(ri32(stateBase + 0x6800u + 4u * v36),
                              sar32(sub32(ri32(stateBase + 0x6800u + 4u * v36 + 4u), v35), 1));
        wi32(stateBase + 0x6800u + 4u * v36, v35);
        wi32(stateBase + 0x6800u + 4u * v36 + 4u, v37);

        const u32 v38 = i + idx3;
        wi32(stateBase + 0x13800u + 4u * v38, v37);
    }

    fn_4e520(stateBase, mix, 2812, 0, 0);
    fn_4e520(stateBase, mix, 330, 0, 0);
    fn_4e520(stateBase, mix, 1778, 1, 0);
    fn_4e520(stateBase, mix, 66, 1, 0);
    fn_4e520(stateBase, mix, 1820, 2, 0);
    fn_4e520(stateBase, mix, 980, 2, 0);
    fn_4e520(stateBase, mix, 1704, 3, 0);
    fn_4e520(stateBase, mix, 0, 3, 0);
    fn_4e520(stateBase, mix, 2812, 0, 1);
    fn_4e520(stateBase, mix, 1406, 0, 1);
    fn_4e520(stateBase, mix, 1778, 1, 1);
    fn_4e520(stateBase, mix, 76, 1, 1);
    fn_4e520(stateBase, mix, 1820, 2, 1);
    fn_4e520(stateBase, mix, 244, 2, 1);
    fn_4e520(stateBase, mix, 1704, 3, 1);
    fn_4e520(stateBase, mix, 0, 3, 1);

    auto advance = [&](u32 off, u32 step, u32 limit) {
        u32 v = r32(stateBase + off) + step;
        if (v >= limit)
            v = 0;
        w32(stateBase + off, v);
    };
    advance(0x15800, 256, 3328);
    advance(0x15804, 256, 2816);
    advance(0x15808, 256, 3072);
    advance(0x1580C, 256, 2048);
    advance(0x15810, 512, 512);
    advance(0x15814, 512, 1280);
    advance(0x15818, 512, 768);
    advance(0x1581C, 512, 2048);
}

} // namespace

void Engine::setEffectsFlags(u32 flags)
{
    w32(r32(renderer + kRendererFlagsPtr), flags);
}

u32 Engine::effectsFlags() const
{
    return r32(r32(renderer + kRendererFlagsPtr));
}

void Engine::renderBlock(i16* outFrames)
{
    fn_4fd40(outputBuffer + kHalfBlockBytes);
    if (outFrames != nullptr)
        std::memcpy(outFrames, mem.raw(outputBuffer + kHalfBlockBytes), kBlockBytes);
}

class CompiledVxdSynth::Impl {
public:
    explicit Impl(const std::filesystem::path& ecwPath)
        : engine(ecwPath)
    {
    }

    Engine engine;
};

CompiledVxdSynth::CompiledVxdSynth(const std::filesystem::path& ecwPath)
    : impl(std::make_unique<Impl>(ecwPath))
{
}

CompiledVxdSynth::~CompiledVxdSynth() = default;

void CompiledVxdSynth::sendMidi(std::uint32_t dword)
{
    impl->engine.sendMidi(dword);
}

void CompiledVxdSynth::renderBlock(std::int16_t* outFrames)
{
    impl->engine.renderBlock(outFrames);
}

void CompiledVxdSynth::setEffectsFlags(std::uint32_t flags)
{
    impl->engine.setEffectsFlags(flags);
}

std::uint32_t CompiledVxdSynth::effectsFlags() const
{
    return impl->engine.effectsFlags();
}

} // namespace ecw
