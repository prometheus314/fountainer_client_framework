// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// HMAC-Auth: der GOLDEN VECTOR (AUTH-CONTRACT.md, identisch zu
// fountainer_server/tests/test_auth_golden.py und zur ESP32-Seite) ist das
// Gate fuer die Interoperabilitaet — schlaegt er fehl, stimmt die
// Kanonisierung oder die MAC-Bildung nicht.
#include "fountainer/protocol/auth.hpp"


#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "fountainer/protocol/canonical.hpp"

using namespace fountainer::protocol;
using nlohmann::json;

namespace {

// Testschluessel des Golden Vectors (KEIN Geheimnis): 000102...1f
std::vector<std::uint8_t> golden_key()
{
    std::vector<std::uint8_t> key(32);
    for (int i = 0; i < 32; i++) {
        key[i] = static_cast<std::uint8_t>(i);
    }
    return key;
}

// Auth-Kontext des Golden Vectors: Golden-Key, kid "1", Geraete-ID sowie
// server_nonce und client_nonce aus dem AUTH-CONTRACT.
AuthContext golden_ctx()
{
    return AuthContext{golden_key(), "1", "esp32-a1b2c3d4e5f6",
                       "9f3aK2pL0xQ7sV4nB1dC8g==",
                       "Yt8m1Q5fT3oQh2bJ0a9w7w=="};
}

// Nachricht des Golden Vectors: command "set_state" mit target_state "On"
// samt Envelope-Feldern (v, type, ts, msg_id), noch ohne auth-Block.
json golden_msg()
{
    return {{"v", 2}, {"type", "command"}, {"ts", 1718370040000},
            {"msg_id", "cmd-7"}, {"command", "set_state"},
            {"target_state", "On"}};
}

}  // namespace

// Von der Golden-Nachricht bleiben nach Abzug der Envelope-Felder nur
// command und target_state; kanonische Serialisierung und SHA-256 muessen
// byte-genau den Vertragswerten entsprechen.
TEST_CASE("golden vector: canonical body and hash")
{
    const json msg = golden_msg();
    CHECK(canonical_serialize(canonical_body(msg)) ==
          R"({"command":"set_state","target_state":"On"})");
    CHECK(body_hash_hex(msg) ==
          "df69a908821ed289cbaf08d81b4ae7369a6099afb684e1925890053cd255e9e2");
}

// MAC der Golden-Nachricht in Richtung s2c mit kid "1" und seq 1 muss den
// im AUTH-CONTRACT festgelegten base64-Wert ergeben (MAC-Eingabe + HMAC).
TEST_CASE("golden vector: mac")
{
    const json msg = golden_msg();
    const AuthContext ctx = golden_ctx();
    const std::string raw = mac_input(msg, ctx, Direction::S2c, "1", 1);
    CHECK(compute_mac(ctx.key, raw) == "QsNu1LP0C0yOt5Gvftvbzg==");
}

// sign() setzt auth {kid, seq, mac} und verify() akzeptiert die Nachricht
// mit demselben Kontext; nach Aenderung eines Body-Werts schlaegt verify()
// mit mac_mismatch fehl.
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

// verify() nennt den passenden Ablehnungsgrund: ohne auth-Block
// missing_auth, bei fremdem kid kid_mismatch, bei nicht ganzzahliger seq
// bad_seq (jeweils bevor der MAC ueberhaupt verglichen wird).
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

// AntiReplay akzeptiert nur streng steigende Sequenzen: gleiche oder
// kleinere Werte werden abgelehnt und veraendern den gemerkten Stand nicht.
TEST_CASE("anti-replay: strictly increasing")
{
    AntiReplay replay;
    CHECK(replay.check(1));
    CHECK(replay.check(2));
    CHECK_FALSE(replay.check(2));   // gleich -> Replay
    CHECK_FALSE(replay.check(1));   // kleiner -> Replay
    CHECK(replay.check(3));
    CHECK(replay.last() == 3);
}

// Regression: Vorzeichenlose Zahlen ueber 2^63 gingen als negative Zahl in
// die MAC-Eingabe ein. Erwartet: der Wert steht unveraendert im Eingabetext.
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
