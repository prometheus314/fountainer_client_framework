// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Envelope layer and message table (META).
#include "fountainer/protocol/envelope.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "fountainer/protocol/fountain_messages.hpp"

using namespace fountainer;
using fountainer::protocol::build_message;
using nlohmann::json;

TEST_CASE("wire version follows the META table")
{
    CHECK(build_message("hello_ack")["v"] == 1);
    CHECK(build_message("ota_none")["v"] == 2);
    CHECK(build_message("dp_read")["v"] == 2);
}

// Body fields lie flat next to type/ts/msg_id, no nested body object.
TEST_CASE("body fields land at the top level")
{
    const json msg = build_message("dp_read", {{"names", json::array()}},
                                  "s-1", "", 42);
    CHECK(msg["type"] == "dp_read");
    CHECK(msg["ts"] == 42);
    CHECK(msg["msg_id"] == "s-1");
    CHECK_FALSE(msg.contains("in_reply_to"));
    CHECK(msg["names"] == json::array());
}

TEST_CASE("in_reply_to is set when given and msg_id is omitted when empty")
{
    const json msg = build_message("ota_none", json::object(), "", "d-7");
    CHECK(msg["in_reply_to"] == "d-7");
    CHECK_FALSE(msg.contains("msg_id"));
}

TEST_CASE("unknown message types are rejected")
{
    CHECK_THROWS(build_message("definitely_not_a_type"));
}

TEST_CASE("now_ms is wall-clock milliseconds and build_message stamps it by default")
{
    const auto before = protocol::now_ms();
    const auto msg = protocol::build_message("dp_read", {{"names", json::array()}});
    const auto after = protocol::now_ms();
    CHECK(before > 1'600'000'000'000);   // after 2020, i.e. milliseconds
    CHECK(msg["ts"].get<std::int64_t>() >= before);
    CHECK(msg["ts"].get<std::int64_t>() <= after);
    CHECK_FALSE(msg.contains("msg_id"));
    // A non-object body is ignored.
    CHECK(protocol::build_message("heartbeat", json::array({1, 2}), "", "", 5).size() == 3);
}

TEST_CASE("META table: every entry is findable and responses are consistent")
{
    for (const auto& meta : protocol::kMessages) {
        const auto* found = protocol::find_meta(meta.name);
        REQUIRE(found == &meta);
        CHECK(meta.response_count <= 2);
        if (meta.request) CHECK(meta.response_count > 0);   // requests expect a response
        for (std::uint8_t i = 0; i < meta.response_count; i++) {
            CHECK(protocol::find_meta(meta.responses[i]) != nullptr);
            CHECK(meta.accepts_response(meta.responses[i]));
        }
        CHECK_FALSE(meta.accepts_response(""));
    }
    CHECK(protocol::find_meta("nope") == nullptr);
    CHECK(protocol::find_meta("hello")->wire == protocol::kHandshakeVersion);
    CHECK(protocol::find_meta("dp_read")->wire == protocol::kWireVersion);
}
