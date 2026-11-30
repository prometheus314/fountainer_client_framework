// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// HMAC auth. The golden vector (AUTH-CONTRACT.md, identical to the server and
// ESP32 side) is the gate for interoperability.
#include "fountainer/protocol/auth.hpp"


#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "fountainer/protocol/canonical.hpp"

using namespace fountainer::protocol;
using nlohmann::json;

namespace {

// Test key of the golden vector (NOT a secret): 000102...1f
std::vector<std::uint8_t> golden_key()
{
    std::vector<std::uint8_t> key(32);
    for (int i = 0; i < 32; i++) {
        key[i] = static_cast<std::uint8_t>(i);
    }
    return key;
}

// Auth context of the golden vector per AUTH-CONTRACT.
AuthContext golden_ctx()
{
    return AuthContext{golden_key(), "1", "esp32-a1b2c3d4e5f6",
                       "9f3aK2pL0xQ7sV4nB1dC8g==",
                       "Yt8m1Q5fT3oQh2bJ0a9w7w=="};
}

// Message of the golden vector, still without the auth block.
json golden_msg()
{
    return {{"v", 2}, {"type", "command"}, {"ts", 1718370040000},
            {"msg_id", "cmd-7"}, {"command", "set_state"},
            {"target_state", "On"}};
}

}  // namespace

TEST_CASE("golden vector: canonical body and hash")
{
    const json msg = golden_msg();
    CHECK(canonical_serialize(canonical_body(msg)) ==
          R"({"command":"set_state","target_state":"On"})");
    CHECK(body_hash_hex(msg) ==
          "df69a908821ed289cbaf08d81b4ae7369a6099afb684e1925890053cd255e9e2");
}

TEST_CASE("golden vector: mac")
{
    const json msg = golden_msg();
    const AuthContext ctx = golden_ctx();
    const std::string raw = mac_input(msg, ctx, Direction::S2c, "1", 1);
    CHECK(compute_mac(ctx.key, raw) == "QsNu1LP0C0yOt5Gvftvbzg==");
}

TEST_CASE("sign/verify roundtrip and tamper detection")
{
    const AuthContext ctx = golden_ctx();
    json msg = {{"v", 2}, {"type", "dp_write"}, {"ts", 123},
                {"msg_id", "w-1"},
                {"dp", {{"Fon_Report_Interval", 5}}}};
    sign(msg, ctx, 1, Direction::S2c);
    REQUIRE(msg.contains("auth"));
    CHECK(msg["auth"]["kid"] == "1");
    CHECK(msg["auth"]["seq"] == 1);
    CHECK(verify(msg, ctx, Direction::S2c).ok);

    msg["dp"]["Fon_Report_Interval"] = 999;
    const VerifyResult tampered = verify(msg, ctx, Direction::S2c);
    CHECK_FALSE(tampered.ok);
    CHECK(tampered.reason == "mac_mismatch");
}

TEST_CASE("verify rejects missing auth, kid mismatch, bad seq")
{
    const AuthContext ctx = golden_ctx();
    json msg = golden_msg();
    CHECK(verify(msg, ctx, Direction::S2c).reason == "missing_auth");

    msg["auth"] = {{"kid", "2"}, {"seq", 1}, {"mac", "x"}};
    CHECK(verify(msg, ctx, Direction::S2c).reason == "kid_mismatch");

    msg["auth"] = {{"kid", "1"}, {"seq", "not-a-number"}, {"mac", "x"}};
    CHECK(verify(msg, ctx, Direction::S2c).reason == "bad_seq");
}

TEST_CASE("anti-replay: strictly increasing")
{
    AntiReplay replay;
    CHECK(replay.check(1));
    CHECK(replay.check(2));
    CHECK_FALSE(replay.check(2));   // equal -> replay
    CHECK_FALSE(replay.check(1));   // smaller -> replay
    CHECK(replay.check(3));
    CHECK(replay.last() == 3);
}

// Regression: numbers above 2^63 entered the MAC input as a negative number.
TEST_CASE("mac input keeps large unsigned envelope numbers intact")
{
    AuthContext ctx;
    ctx.device_id = "esp32-test";
    nlohmann::json msg = {{"v", 2}, {"type", "dp_read"},
                          {"ts", std::uint64_t{18446744073709551615ull}}};
    const std::string input = mac_input(msg, ctx, Direction::S2c, "1", 1);
    CHECK(input.find("18446744073709551615") != std::string::npos);
    CHECK(input.find("-1") == std::string::npos);
}
