// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Envelope-Schicht und Nachrichtentabelle: Wire-Version aus der
// META-Tabelle, optionale Felder, Zeitstempel, Ablehnung unbekannter Typen
// und die Konsistenz der Tabelle selbst.
#include "fountainer/protocol/envelope.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "fountainer/protocol/fountain_messages.hpp"

using namespace fountainer;
using fountainer::protocol::build_message;
using nlohmann::json;

// Das Feld v kommt aus der Nachrichtentabelle: der Handshake-Typ hello_ack
// traegt 1, die uebrigen Typen (ota_none, dp_read) tragen 2.
TEST_CASE("wire version follows the META table")
{
    CHECK(build_message("hello_ack")["v"] == 1);
    CHECK(build_message("ota_none")["v"] == 2);
    CHECK(build_message("dp_read")["v"] == 2);
}

// Body-Felder werden flach neben type, ts und msg_id eingefuegt (kein
// verschachteltes body-Objekt); bei leerem in_reply_to fehlt das Feld ganz.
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

// Mit in_reply_to und leerer msg_id: in_reply_to wird gesetzt, msg_id
// fehlt.
TEST_CASE("in_reply_to is set when given and msg_id is omitted when empty")
{
    const json msg = build_message("ota_none", json::object(), "", "d-7");
    CHECK(msg["in_reply_to"] == "d-7");
    CHECK_FALSE(msg.contains("msg_id"));
}

// Ein Typ ausserhalb der Nachrichtentabelle laesst build_message werfen.
TEST_CASE("unknown message types are rejected")
{
    CHECK_THROWS(build_message("definitely_not_a_type"));
}

// now_ms liefert Unix-Zeit in Millisekunden; build_message ohne ts-Argument
// stempelt die aktuelle Zeit, laesst msg_id ohne Angabe weg und uebernimmt
// einen Body, der kein Objekt ist, nicht (es bleiben nur v/type/ts).
TEST_CASE("now_ms is wall-clock milliseconds and build_message stamps it by default")
{
    const auto before = protocol::now_ms();
    const auto msg = protocol::build_message("dp_read", {{"names", json::array()}});
    const auto after = protocol::now_ms();
    CHECK(before > 1'600'000'000'000);   // nach 2020, also Millisekunden
    CHECK(msg["ts"].get<std::int64_t>() >= before);
    CHECK(msg["ts"].get<std::int64_t>() <= after);
    CHECK_FALSE(msg.contains("msg_id"));
    // Nicht-Objekt-Body wird ignoriert.
    CHECK(protocol::build_message("heartbeat", json::array({1, 2}), "", "", 5).size() == 3);
}

// Konsistenz der Nachrichtentabelle kMessages: find_meta findet jeden
// Eintrag unter seinem Namen, kein Eintrag hat mehr als zwei Antworttypen,
// Requests mindestens einen, und jeder Antworttyp ist selbst ein bekannter
// Typ. Unbekannte Namen liefern nullptr; hello traegt die Handshake-Version,
// dp_read die Wire-Version.
TEST_CASE("META table: every entry is findable and responses are consistent")
{
    for (const auto& meta : protocol::kMessages) {
        const auto* found = protocol::find_meta(meta.name);
        REQUIRE(found == &meta);
        CHECK(meta.response_count <= 2);
        if (meta.request) CHECK(meta.response_count > 0);   // Requests erwarten eine Antwort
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
