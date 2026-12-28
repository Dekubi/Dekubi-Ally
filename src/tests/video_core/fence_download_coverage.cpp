// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <deque>
#include <limits>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/buffer_cache/fence_download_coverage.h"
#include "video_core/buffer_cache/readback_history.h"
#include "video_core/query_cache/stable_slots.h"
#include "video_core/renderer_vulkan/vk_query_copy.h"

namespace {
using VideoCommon::CoveringFenceDownload;
using VideoCommon::ReadbackHistory;
using Ranges = Common::RangeSet<DAddr>;
} // namespace

TEST_CASE("Fence copies retain byte holes and visit a repeated page only once per group",
          "[video_core][readback]") {
    using Span = std::pair<DAddr, DAddr>;
    Ranges dirty;
    dirty.Add(16, 8);
    dirty.Add(4096 + 8, 8);
    dirty.Add(4096 + 48, 16);
    dirty.Add(8192 - 8, 32);
    std::vector<Span> copies;
    const auto add = [&](DAddr start, DAddr end) { copies.emplace_back(start, end); };
    VideoCommon::FenceDownloadCursor first;
    first.Visit(4096, 4096, dirty, add);
    first.Visit(4096, 4096, dirty, add);
    first.Visit(4096, 8192, dirty, add);
    VideoCommon::FenceDownloadCursor second;
    second.Visit(0, 4096, dirty, add);
    second.Visit(0, 0, dirty, add);
    second.Visit(std::numeric_limits<DAddr>::max() - 16, 64, dirty, add);
    const std::vector<Span> expected{{4104, 4112}, {4144, 4160}, {8184, 8192},
                                     {8192, 8216}, {16, 24}};
    REQUIRE(copies == expected);
}

TEST_CASE("Readback lookahead consumes only matching, unexpired page predictions",
          "[video_core][readback]") {
    ReadbackHistory history;
    CHECK_FALSE(history.Take(0, 0));
    history.Remember(0, 10);
    CHECK(history.Take(0, 10 + ReadbackHistory::Lifetime - 1));
    CHECK_FALSE(history.Take(0, 10 + ReadbackHistory::Lifetime - 1));
    history.Remember(7, 10);
    CHECK_FALSE(history.Take(7, 10 + ReadbackHistory::Lifetime));
    history.Remember(7, 160);
    history.Remember(7 + ReadbackHistory::Capacity, 161);
    CHECK_FALSE(history.Take(7, 162));
    CHECK(history.Take(7 + ReadbackHistory::Capacity, 162));
}

TEST_CASE("Readback lookahead limits fence traffic even across a burst of new writes",
          "[video_core][readback]") {
    ReadbackHistory history;
    for (u64 page = 0; page <= ReadbackHistory::Budget; ++page) {
        history.Remember(page, 4);
        REQUIRE(history.Take(page, 24) == (page < ReadbackHistory::Budget));
    }
    CHECK_FALSE(history.Take(ReadbackHistory::Budget, 25));
    history.Remember(1, 24);
    CHECK(history.Take(1, 25));
}

TEST_CASE("A fence must cover every dirty byte before replacing a read flush",
          "[video_core][readback]") {
    Ranges dirty, uncommitted;
    std::deque<Ranges> pending(3);
    constexpr DAddr base = 0x1'0000'0000;
    auto covering = [&] {
        return CoveringFenceDownload(base, 4096, dirty, uncommitted, pending);
    };
    CHECK_FALSE(covering());
    dirty.Add(base - 8, 24);
    pending[0].Add(base + 8, 8);
    CHECK_FALSE(covering());
    pending[1].Add(base, 7);
    CHECK_FALSE(covering());
    pending[1].Add(base + 7, 1);
    CHECK(covering() == 1);
    pending[2].Add(base + 4096, 4);
    CHECK(covering() == 1);
    dirty.Add(base + 4092, 8);
    CHECK_FALSE(covering());
    pending[0].Add(base + 4092, 4);
    CHECK(covering() == 1);
    pending[2].Add(base + 3, 8);
    CHECK(covering() == 2);
    pending[0].Subtract(base + 14, 1);
    CHECK_FALSE(covering());
    pending[2].Add(base + 14, 1);
    uncommitted.Add(base + 14, 1);
    CHECK_FALSE(covering());
    uncommitted.Clear();
    CHECK(covering() == 2);
}

TEST_CASE("Pending downloads agree with a byte-wise reference across rewrites",
          "[video_core][readback]") {
    std::mt19937 random{0xdec0de};
    constexpr size_t width = 64;
    for (int trial = 0; trial < 1024; ++trial) {
        Ranges dirty, uncommitted;
        std::deque<Ranges> pending(random() % 6);
        std::array<bool, width> written{};
        std::array<std::optional<size_t>, width> latest{};
        for (size_t i = 0; i < 4; ++i) {
            const size_t start = random() % width;
            const size_t end = start + 1 + random() % (width - start);
            dirty.Add(start, end - start);
            for (size_t j = start; j < end; ++j) {
                written[j] = true;
            }
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            for (size_t j = 0; j < 3; ++j) {
                const size_t start = random() % width;
                const size_t end = start + 1 + random() % (width - start);
                pending[i].Add(start, end - start);
                for (size_t k = start; k < end; ++k) {
                    latest[k] = i;
                }
            }
        }
        std::optional<size_t> expected;
        for (size_t i = 0; i < width; ++i) {
            if (!written[i]) {
                continue;
            }
            if (!latest[i]) {
                expected.reset();
                break;
            }
            expected = (std::max)(expected, latest[i]);
        }
        CAPTURE(trial);
        REQUIRE(CoveringFenceDownload(0, width, dirty, uncommitted, pending) == expected);
    }
}

TEST_CASE("StableSlots preserves element addresses across segment growth", "[video_core][query]") {
    VideoCommon::StableSlots<u64, 4> slots;
    std::vector<const u64*> addresses;
    for (u64 i = 0; i < 64; ++i) {
        u64& entry = slots.emplace_back(i * 3 + 7);
        addresses.push_back(&entry);
    }
    REQUIRE(slots.size() == 64);
    for (u64 i = 0; i < 64; ++i) {
        REQUIRE(&slots[i] == addresses[i]);
        REQUIRE(slots[i] == i * 3 + 7);
    }
}

TEST_CASE("NonOverlappingQueryCopies keeps the last writer per byte", "[video_core][query]") {
    const std::array<VkBufferCopy, 3> input{{
        {.srcOffset = 0, .dstOffset = 0, .size = 16},
        {.srcOffset = 100, .dstOffset = 4, .size = 8},
        {.srcOffset = 200, .dstOffset = 8, .size = 8},
    }};
    const auto out = Vulkan::NonOverlappingQueryCopies(input);
    std::array<u64, 16> bytes{};
    for (const auto& c : out) {
        for (VkDeviceSize i = 0; i < c.size; ++i) {
            bytes[c.dstOffset + i] = c.srcOffset + i;
        }
    }
    // [0..4) from copy 0 (0..4), [4..8) from copy 1 (100..104), [8..16) from copy 2 (200..208)
    for (size_t i = 0; i < 4; ++i) {
        CHECK(bytes[i] == i);
    }
    for (size_t i = 4; i < 8; ++i) {
        CHECK(bytes[i] == 100 + (i - 4));
    }
    for (size_t i = 8; i < 16; ++i) {
        CHECK(bytes[i] == 200 + (i - 8));
    }
}
