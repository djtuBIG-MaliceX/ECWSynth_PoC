#include <catch2/catch_test_macros.hpp>

#include "vxd_compiled.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr int kSamplesPerBlock = 512;

std::filesystem::path testBankPath()
{
#ifdef ECWSYNTH_TEST_BANK
    const std::filesystem::path configured = ECWSYNTH_TEST_BANK;
    std::error_code ec;
    if (std::filesystem::is_regular_file(configured, ec))
        return configured;
#endif
    const std::filesystem::path candidates[] = {
        std::filesystem::path("tests") / "DOSTEST.ECW",
        std::filesystem::path("..") / "tests" / "DOSTEST.ECW",
        std::filesystem::path("..") / ".." / "tests" / "DOSTEST.ECW",
    };
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec))
            return candidate;
    }
    return {};
}

std::vector<std::int16_t> renderNoteSequence(
    const std::filesystem::path& bankPath, std::uint8_t note,
    std::uint8_t velocity, int noteBlocks, int releaseBlocks)
{
    ecw::CompiledVxdSynth synth(bankPath);
    synth.setEffectsFlags(0);
    std::vector<std::int16_t> result;
    std::vector<std::int16_t> block(kSamplesPerBlock);

    synth.sendMidi(0x90u | (static_cast<std::uint32_t>(note) << 8)
                   | (static_cast<std::uint32_t>(velocity) << 16));
    for (int i = 0; i < noteBlocks; ++i) {
        synth.renderBlock(block.data());
        result.insert(result.end(), block.begin(), block.end());
    }
    synth.sendMidi(0x80u | (static_cast<std::uint32_t>(note) << 8));
    for (int i = 0; i < releaseBlocks; ++i) {
        synth.renderBlock(block.data());
        result.insert(result.end(), block.begin(), block.end());
    }
    return result;
}

bool allZero(const std::vector<std::int16_t>& samples)
{
    return std::all_of(samples.begin(), samples.end(),
                       [](std::int16_t value) { return value == 0; });
}

std::uint32_t effectFlags(int reverb, int chorus, int spatial)
{
    return (static_cast<std::uint32_t>(reverb & 3) << 16)
        | (static_cast<std::uint32_t>(chorus & 3) << 8)
        | static_cast<std::uint32_t>(spatial & 3);
}

std::vector<std::int16_t> renderWithEffects(
    const std::filesystem::path& bankPath, std::uint32_t flags,
    int blocks = 4)
{
    ecw::CompiledVxdSynth synth(bankPath);
    synth.setEffectsFlags(flags);
    synth.sendMidi(0x90u | (60u << 8) | (100u << 16));
    std::vector<std::int16_t> result;
    std::vector<std::int16_t> block(kSamplesPerBlock);
    for (int i = 0; i < blocks; ++i) {
        synth.renderBlock(block.data());
        result.insert(result.end(), block.begin(), block.end());
    }
    return result;
}

} // namespace

TEST_CASE("compiled synth renders deterministic MIDI note playback", "[synth]")
{
    const auto bankPath = testBankPath();
    REQUIRE_FALSE(bankPath.empty());
    REQUIRE(std::filesystem::is_regular_file(bankPath));

    ecw::CompiledVxdSynth synth(bankPath);
    synth.setEffectsFlags(0);
    std::vector<std::int16_t> block(kSamplesPerBlock);

    synth.renderBlock(block.data());
    REQUIRE(allZero(block));

    synth.sendMidi(0x90u | (60u << 8) | (100u << 16));
    synth.renderBlock(block.data());
    REQUIRE_FALSE(allZero(block));

    synth.sendMidi(0x80u | (60u << 8));
    synth.renderBlock(block.data());
    REQUIRE_FALSE(allZero(block));

    const auto first = renderNoteSequence(bankPath, 60, 100, 4, 4);
    const auto second = renderNoteSequence(bankPath, 60, 100, 4, 4);
    REQUIRE(first == second);
    REQUIRE_FALSE(allZero(first));
}

TEST_CASE("compiled synth effect flags are deterministic across instances",
          "[synth][effects]")
{
    const auto bankPath = testBankPath();
    REQUIRE_FALSE(bankPath.empty());
    REQUIRE(std::filesystem::is_regular_file(bankPath));

    ecw::CompiledVxdSynth first(bankPath);
    ecw::CompiledVxdSynth second(bankPath);
    constexpr std::uint32_t flags = (2u << 16) | (1u << 8) | 0u;
    first.setEffectsFlags(flags);
    second.setEffectsFlags(flags);
    REQUIRE(first.effectsFlags() == flags);
    REQUIRE(second.effectsFlags() == flags);

    const std::uint32_t noteOn = 0x90u | (60u << 8) | (100u << 16);
    first.sendMidi(noteOn);
    second.sendMidi(noteOn);

    std::vector<std::int16_t> left(kSamplesPerBlock);
    std::vector<std::int16_t> right(kSamplesPerBlock);
    for (int i = 0; i < 3; ++i) {
        first.renderBlock(left.data());
        second.renderBlock(right.data());
        REQUIRE(left == right);
        REQUIRE_FALSE(allZero(left));
    }
}

TEST_CASE("decompiled engine effect toggles change output and compose",
          "[synth][effects]")
{
    const auto bankPath = testBankPath();
    REQUIRE_FALSE(bankPath.empty());
    REQUIRE(std::filesystem::is_regular_file(bankPath));

    const auto dry = renderWithEffects(bankPath, effectFlags(0, 0, 0));
    const auto reverb = renderWithEffects(bankPath, effectFlags(2, 0, 0));
    const auto chorus = renderWithEffects(bankPath, effectFlags(0, 1, 0));
    const auto spatial = renderWithEffects(bankPath, effectFlags(0, 0, 1));
    const auto reverbChorus = renderWithEffects(bankPath, effectFlags(2, 1, 0));
    const auto reverbSpatial = renderWithEffects(bankPath, effectFlags(2, 0, 1));
    const auto chorusSpatial = renderWithEffects(bankPath, effectFlags(0, 1, 1));
    const auto allEffects = renderWithEffects(bankPath, effectFlags(2, 1, 1));

    REQUIRE_FALSE(reverb == dry);
    REQUIRE_FALSE(chorus == dry);
    REQUIRE_FALSE(spatial == dry);

    // The decompiled engine intentionally fixes the original driver's effect
    // priority bug: combined effects must differ from each single effect.
    REQUIRE_FALSE(reverbChorus == dry);
    REQUIRE_FALSE(reverbChorus == reverb);
    REQUIRE_FALSE(reverbChorus == chorus);
    REQUIRE_FALSE(reverbSpatial == reverb);
    REQUIRE_FALSE(reverbSpatial == spatial);
    REQUIRE_FALSE(chorusSpatial == chorus);
    REQUIRE_FALSE(chorusSpatial == spatial);
    REQUIRE_FALSE(allEffects == dry);
    REQUIRE_FALSE(allEffects == reverbChorus);
    REQUIRE_FALSE(allEffects == reverb);
    REQUIRE_FALSE(allEffects == chorus);
    REQUIRE_FALSE(allEffects == spatial);
}

TEST_CASE("decompiled engine effect flags can be toggled back to dry",
          "[synth][effects]")
{
    const auto bankPath = testBankPath();
    REQUIRE_FALSE(bankPath.empty());
    REQUIRE(std::filesystem::is_regular_file(bankPath));

    ecw::CompiledVxdSynth synth(bankPath);
    const auto allFlags = effectFlags(2, 1, 1);
    synth.setEffectsFlags(allFlags);
    REQUIRE(synth.effectsFlags() == allFlags);

    synth.setEffectsFlags(0);
    REQUIRE(synth.effectsFlags() == 0);

    synth.sendMidi(0x90u | (60u << 8) | (100u << 16));
    std::vector<std::int16_t> disabled;
    std::vector<std::int16_t> block(kSamplesPerBlock);
    for (int i = 0; i < 4; ++i) {
        synth.renderBlock(block.data());
        disabled.insert(disabled.end(), block.begin(), block.end());
    }

    const auto dry = renderWithEffects(bankPath, 0);
    REQUIRE(disabled == dry);
}
