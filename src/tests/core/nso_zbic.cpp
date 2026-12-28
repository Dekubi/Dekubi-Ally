// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstring>
#include <span>
#include <utility>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "common/common_funcs.h"
#include "common/scope_exit.h"
#include "common/zbic_compression.h"
#include "core/core.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/loader/nso.h"
#include "tests/core/system_test_context.h"

namespace {

// Single-segment ZBIC frame with a final RLE block containing 64 copies of 0x2a.
constexpr std::array<u8, 10> Frame{'Z', 'B', 'I', 'C', 0x20, 64, 0x03, 0x02, 0x00, 0x2a};

FileSys::VectorVfsFile MakeNso(std::span<const u8> data, u32 size) {
    Loader::NSOHeader header{};
    header.magic = Common::MakeMagic('N', 'S', 'O', '0');
    header.flags = (1U << 7) | 1U; // ZBIC, compressed text segment
    header.segments[0].offset = static_cast<u32>(sizeof(header));
    header.segments[0].size = size;
    header.segments_compressed_size[0] = static_cast<u32>(data.size());
    std::vector<u8> bytes(sizeof(header) + data.size());
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), data.data(), data.size());
    return FileSys::VectorVfsFile(std::move(bytes), "test");
}

TEST_CASE("NSO requires exact ZBIC segment output", "[loader][nso][zbic]") {
    REQUIRE(Common::Compression::IsZBIC(Frame));
    std::array<u8, 65> output{};
    REQUIRE(Common::Compression::DecompressDataZBIC(output, Frame) == 64);
    std::array<u8, 65> expected{};
    expected.fill(0x2a);
    expected.back() = 0;
    REQUIRE(output == expected);

    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    Kernel::KProcess process(system.Kernel());
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };
    const auto loads = [&](std::span<const u8> data, u32 size) {
        return Loader::AppLoader_NSO::LoadModule(process, system, MakeNso(data, size), 0, false,
                                                 false)
            .has_value();
    };
    REQUIRE(loads(Frame, 64));
    CHECK_FALSE(loads(Frame, 65));
    CHECK_FALSE(loads(Frame, 63));
    CHECK_FALSE(loads(std::span{Frame}.first(Frame.size() - 1), 64));
    auto malformed = Frame;
    malformed[0] = 0;
    CHECK_FALSE(loads(malformed, 64));
}

} // namespace
