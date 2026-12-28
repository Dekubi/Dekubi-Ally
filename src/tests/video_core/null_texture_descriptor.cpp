// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include "video_core/textures/texture.h"

namespace {
using namespace Tegra::Texture;

TEST_CASE("Unassigned texture slots compile as normalized 2D RGBA8", "[video_core][texture]") {
    TICEntry entry{};
    entry.raw.fill(0);
    SECTION("Pokemon Legends Z-A empty slot") {}
    SECTION("Ocarina of Time unassigned UNORM slot") {
        entry.r_type.Assign(ComponentType::UNORM);
        entry.g_type.Assign(ComponentType::UNORM);
        entry.b_type.Assign(ComponentType::UNORM);
        entry.a_type.Assign(ComponentType::UNORM);
    }
    const auto result = NormalizeEmptyTextureDescriptor(entry);
    CHECK(result.Address() == 0);
    CHECK(result.format.Value() == TextureFormat::A8B8G8R8);
    CHECK(result.texture_type.Value() == TextureType::Texture2D);
    CHECK(result.normalized_coords.Value() == 1);
    CHECK(result.r_type.Value() == ComponentType::UNORM);
    CHECK(result.g_type.Value() == ComponentType::UNORM);
    CHECK(result.b_type.Value() == ComponentType::UNORM);
    CHECK(result.a_type.Value() == ComponentType::UNORM);
}

TEST_CASE("Real and malformed texture descriptors remain observable", "[video_core][texture]") {
    TICEntry entry{};
    entry.raw.fill(0);
    SECTION("Typed slot with no address") { entry.format.Assign(TextureFormat::R32G32); }
    SECTION("Zero format with low address") { entry.address_low = 0x1000; }
    SECTION("Zero format with high address") { entry.address_high.Assign(1); }
    SECTION("Bound texture") {
        entry.address_low = 0x2000;
        entry.format.Assign(TextureFormat::R16G16);
        entry.texture_type.Assign(TextureType::Texture3D);
    }
    CHECK(NormalizeEmptyTextureDescriptor(entry).raw == entry.raw);
}
} // namespace
