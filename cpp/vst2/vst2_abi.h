#pragma once

#include <cstddef>
#include <cstdint>

// Minimal independent VST 2.4 binary interface. No Steinberg SDK source is used.

namespace ecwvst {

using vint32 = std::int32_t;
using vintptr = std::intptr_t;

#if defined(_WIN32)
#define ECW_VST_CALL __cdecl
#else
#define ECW_VST_CALL
#endif

struct AEffect;

using HostCallback = vintptr (ECW_VST_CALL *)(AEffect*, vint32, vint32, vintptr,
                                               void*, float);
using DispatcherProc = vintptr (ECW_VST_CALL *)(AEffect*, vint32, vint32,
                                                 vintptr, void*, float);
using ProcessProc = void (ECW_VST_CALL *)(AEffect*, float**, float**, vint32);
using SetParameterProc = void (ECW_VST_CALL *)(AEffect*, vint32, float);
using GetParameterProc = float (ECW_VST_CALL *)(AEffect*, vint32);

struct AEffect {
    vint32 magic;
    DispatcherProc dispatcher;
    ProcessProc process;
    SetParameterProc setParameter;
    GetParameterProc getParameter;
    vint32 numPrograms;
    vint32 numParams;
    vint32 numInputs;
    vint32 numOutputs;
    vint32 flags;
    vintptr reserved1;
    vintptr reserved2;
    vint32 initialDelay;
    vint32 realQualities;
    vint32 offQualities;
    float ioRatio;
    void* object;
    void* user;
    vint32 uniqueID;
    vint32 version;
    ProcessProc processReplacing;
    ProcessProc processDoubleReplacing;
    char future[56];
};

struct VstEvent {
    vint32 type;
    vint32 byteSize;
    vint32 deltaFrames;
    vint32 flags;
    char data[16];
};

struct VstMidiEvent {
    vint32 type;
    vint32 byteSize;
    vint32 deltaFrames;
    vint32 flags;
    vint32 noteLength;
    vint32 noteOffset;
    std::uint8_t midiData[4];
    std::int8_t detune;
    std::uint8_t noteOffVelocity;
    std::uint8_t reserved1;
    std::uint8_t reserved2;
};

struct VstSysexEvent {
    vint32 type;
    vint32 byteSize;
    vint32 deltaFrames;
    vint32 flags;
    vint32 dumpBytes;
    vintptr reserved1;
    char* dump;
    vintptr reserved2;
};

struct VstEvents {
    vint32 numEvents;
    vintptr reserved;
    VstEvent* events[2];
};

constexpr vint32 fourcc(char a, char b, char c, char d)
{
    return (vint32(std::uint8_t(a)) << 24) | (vint32(std::uint8_t(b)) << 16)
        | (vint32(std::uint8_t(c)) << 8) | vint32(std::uint8_t(d));
}

constexpr vint32 kEffectMagic = fourcc('V', 's', 't', 'P');
constexpr vint32 kPluginUniqueId = fourcc('E', 'C', 'W', 'S');

constexpr vint32 kMidiEventType = 1;
constexpr vint32 kSysexEventType = 6;
constexpr vint32 kMidiEventByteSize = 24;
constexpr vint32 kSysexEventByteSize = vint32(sizeof(VstSysexEvent) - 8);

constexpr vint32 kFlagCanReplacing = 1 << 4;
constexpr vint32 kFlagProgramChunks = 1 << 5;
constexpr vint32 kFlagIsSynth = 1 << 8;

enum DispatcherOpcode : vint32 {
    opOpen = 0,
    opClose = 1,
    opSetProgram = 2,
    opGetProgram = 3,
    opSetProgramName = 4,
    opGetProgramName = 5,
    opGetParamLabel = 6,
    opGetParamDisplay = 7,
    opGetParamName = 8,
    opSetSampleRate = 10,
    opSetBlockSize = 11,
    opMainsChanged = 12,
    opEditGetRect = 13,
    opEditOpen = 14,
    opEditClose = 15,
    opEditIdle = 19,
    opGetChunk = 23,
    opSetChunk = 24,
    opProcessEvents = 25,
    opCanBeAutomated = 26,
    opStringToParameter = 27,
    opGetProgramNameIndexed = 29,
    opGetPlugCategory = 35,
    opGetEffectName = 45,
    opGetVendorString = 47,
    opGetProductString = 48,
    opGetVendorVersion = 49,
    opCanDo = 51,
    opGetTailSize = 52,
    opGetVstVersion = 58,
    opStartProcess = 71,
    opStopProcess = 72,
    opSetProcessPrecision = 77,
    opGetMidiInputChannels = 78,
    opGetMidiOutputChannels = 79,
};

enum HostOpcode : vint32 {
    hostVersion = 1,
    hostWantMidi = 6,
};

enum PlugCategory : vint32 {
    plugCategorySynth = 2,
};

static_assert(sizeof(VstEvent) == 32, "VST event ABI mismatch");
static_assert(sizeof(VstMidiEvent) == 32, "VST MIDI event ABI mismatch");
static_assert(offsetof(VstMidiEvent, midiData) == 24, "VST MIDI data ABI mismatch");
static_assert(sizeof(VstSysexEvent) == (sizeof(void*) == 8 ? 48 : 32),
              "VST SysEx event ABI mismatch");
static_assert(sizeof(AEffect) == (sizeof(void*) == 8 ? 192 : 144),
              "VST effect ABI mismatch");
static_assert(offsetof(AEffect, processReplacing) == (sizeof(void*) == 8 ? 120 : 80),
              "VST processReplacing ABI mismatch");

} // namespace ecwvst
