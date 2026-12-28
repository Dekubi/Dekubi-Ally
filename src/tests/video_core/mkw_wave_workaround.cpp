// SPDX-License-Identifier: GPL-3.0-or-later

#include <numeric>
#include <catch2/catch_test_macros.hpp>
#include "video_core/mkw_wave_workaround.h"

namespace {
constexpr u64 WaveKey = 0x5a4f3726590efb17ULL;

Shader::Ampere::LoweredProgram WaveFixture() {
    Shader::Ampere::LoweredProgram program;
    program.source_size = 0x3b0;
    program.source_instruction_offsets.resize(0x3b0 / sizeof(Shader::Ampere::Instruction));
    // Allow for one source instruction expanding to two before the insertion point.
    program.instructions.resize(program.source_instruction_offsets.size() + 1);
    std::iota(program.instructions.begin(), program.instructions.end(), u64{0});
    std::iota(program.source_instruction_offsets.begin() + 1,
              program.source_instruction_offsets.end(), 2U);
    return program;
}

TEST_CASE("MKW wave fallback preserves the native address map", "[video_core][ampere]") {
    auto program = WaveFixture();
    const auto before = program;
    REQUIRE(VideoCommon::ApplyMkwZeroDepthFallback(WaveKey, program));
    constexpr size_t next = 0x2d0 / sizeof(Shader::Ampere::Instruction);
    const auto start = before.source_instruction_offsets[next];
    REQUIRE(program.instructions.size() == before.instructions.size() + 3);
    CHECK((program.instructions[start] >> 52) == 0x5c4);
    CHECK((program.instructions[start + 1] >> 52) == 0x5b5);
    CHECK((program.instructions[start + 2] & 0xff) == 4);
    for (size_t i = 0; i < before.source_instruction_offsets.size(); ++i) {
        const auto offset = program.source_instruction_offsets[i];
        REQUIRE(offset == before.source_instruction_offsets[i] + (i < next ? 0U : 3U));
        CHECK(program.instructions[offset] == before.instructions[before.source_instruction_offsets[i]]);
    }
}

TEST_CASE("MKW wave fallback leaves unrelated or unsafe lowerings intact", "[video_core][ampere]") {
    auto program = WaveFixture();
    u64 key = WaveKey;
    SECTION("Different shader") { ++key; }
    SECTION("Truncated source") { program.source_size -= 16; }
    SECTION("Failed lowering") { program.error = "rejected"; }
    SECTION("Incomplete map") { program.source_instruction_offsets.pop_back(); }
    SECTION("Nonmonotonic offsets") { program.source_instruction_offsets[20] = 1; }
    SECTION("Outside program") { program.source_instruction_offsets.back() = 1000; }
    SECTION("Branch") { program.instructions.front() = 0xe200000000000000ULL; }
    SECTION("Control stack push") { program.instructions.back() = 0xe2b0000000000000ULL; }
    const auto before = program;
    REQUIRE_FALSE(VideoCommon::ApplyMkwZeroDepthFallback(key, program));
    CHECK(program.instructions == before.instructions);
    CHECK(program.source_instruction_offsets == before.source_instruction_offsets);
}
} // namespace
