// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/surface.h"
#include "video_core/texture_cache/image_base.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/util.h"

// Lichii NX2's shorter sample texture, checking both copy directions without a GPU.
TEST_CASE("MSAA aliases count pixels in the destination", "[video_core][msaa_alias]") {
    using namespace VideoCommon;
    constexpr GPUVAddr address = 0x100000;
    for (const u32 samples : {2u, 4u}) {
        CAPTURE(samples);
        ImageInfo target{};
        target.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
        target.type = ImageType::e2D;
        target.size = {64, 64, 1};
        target.block = {0, 3, 0};
        target.num_samples = samples;
        ImageInfo texture = target;
        texture.size.height = 60;
        texture.num_samples = 1;
        ImageBase render{target, address, 0};
        ImageBase view{texture, address, 0};
        REQUIRE(AddImageAlias(render, view, ImageId{1}, ImageId{2}));
        REQUIRE(render.aliased_images.front().copies.size() == 1);
        REQUIRE(view.aliased_images.front().copies.size() == 1);
        const auto& to_render = render.aliased_images.front().copies.front().extent;
        const auto& to_view = view.aliased_images.front().copies.front().extent;
        CHECK(to_render.width == 32);
        CHECK(to_render.height == (samples == 4 ? 30 : 60));
        CHECK(to_view.width == 64);
        CHECK(to_view.height == 60);

        texture.size.width = 63;
        CHECK(False(AliasOptions(target, texture) & RelaxedOptions::Samples));
        texture.size.width = 64;
        target.size.width = 63;
        CHECK(False(AliasOptions(target, texture) & RelaxedOptions::Samples));
        target.size.width = 64;
        target.format = VideoCore::Surface::PixelFormat::BC1_RGBA_UNORM;
        texture.format = VideoCore::Surface::PixelFormat::BC1_RGBA_UNORM;
        CHECK(False(AliasOptions(target, texture) & RelaxedOptions::Samples));
        target.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
        texture.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
        texture.resources.layers = 2;
        CHECK(False(AliasOptions(texture, target) & RelaxedOptions::Samples));
        texture.resources.layers = 1;
        texture.num_samples = samples;
        CHECK(False(AliasOptions(texture, target) & RelaxedOptions::Samples));
    }
}
