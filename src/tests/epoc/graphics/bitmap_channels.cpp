// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>
#include <drivers/graphics/bitmap_channels.h>

TEST_CASE("WebGL bitmap channels respect guest rows and unpack alignment", "[graphics]") {
    using eka2l1::drivers::swap_bitmap_channels;
    const std::uint8_t data[] = { 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120 };
    std::vector<std::uint8_t> out;

    REQUIRE(swap_bitmap_channels<3>(out, data, 7, 1, 2, 0));
    REQUIRE(out == std::vector<std::uint8_t>{ 30, 20, 10, 0, 70, 60, 50, 0 });
    REQUIRE(swap_bitmap_channels<3>(out, data, 11, 1, 2, 2));
    REQUIRE(out == std::vector<std::uint8_t>{ 30, 20, 10, 0, 0, 0, 0, 0, 110, 100, 90, 0, 0, 0, 0, 0 });
    REQUIRE(swap_bitmap_channels<4>(out, data, 12, 1, 2, 2));
    REQUIRE(out == std::vector<std::uint8_t>{ 30, 20, 10, 40, 0, 0, 0, 0, 110, 100, 90, 120, 0, 0, 0, 0 });
    REQUIRE(swap_bitmap_channels<4>(out, data, 8, 1, 2, 0));
    REQUIRE(out == std::vector<std::uint8_t>{ 30, 20, 10, 40, 70, 60, 50, 80 });

    const auto before = out;
    REQUIRE_FALSE(swap_bitmap_channels<3>(out, data, 10, 1, 2, 2));
    REQUIRE_FALSE(swap_bitmap_channels<4>(out, data, 11, 1, 2, 2));
    REQUIRE_FALSE(swap_bitmap_channels<3>(out, data, 6, 2, 1, 1));
    REQUIRE_FALSE(swap_bitmap_channels<3>(out, data, 0, 1, 2, SIZE_MAX));
    REQUIRE_FALSE(swap_bitmap_channels<4>(out, data, 0, 1, SIZE_MAX, 0));
    REQUIRE(out == before);
}
