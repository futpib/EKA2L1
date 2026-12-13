// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>
#include <common/buffer.h>
#include <dispatch/video.h>

TEST_CASE("video controls work without a decoder", "[video]") {
    for (bool legacy : { false, true }) {
        eka2l1::dispatch::epoc_video_player player(nullptr, nullptr, legacy);
        REQUIRE(player.max_volume() == 10);
        REQUIRE(player.current_volume() == 10);
        REQUIRE(player.set_volume(0));
        REQUIRE(player.current_volume() == 0);
        REQUIRE(player.set_volume(20));
        REQUIRE(player.current_volume() == player.max_volume());
        REQUIRE(player.set_volume(4));
        REQUIRE(player.current_volume() == 4);

        REQUIRE_FALSE(player.open_file(u"test.3gp"));
        std::uint8_t data[] = { 0 };
        std::unique_ptr<eka2l1::common::ro_stream> stream =
            std::make_unique<eka2l1::common::ro_buf_stream>(data, sizeof(data));
        REQUIRE_FALSE(player.open_with_custom_stream(stream));
        REQUIRE(stream != nullptr);
        REQUIRE_FALSE(player.play(nullptr));
        REQUIRE(player.position() == 0);
        player.stop();
        player.close();
        player.stop();
        player.close();
        REQUIRE(player.current_volume() == 4);
    }
}
