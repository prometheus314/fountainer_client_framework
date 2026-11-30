// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Fountain-v2.2-Nachrichtentabelle — HANDTRANSKRIPTION der normativen
// Server-Tabelle fountain_proto/_messages.py (META, Z. 46-76). Bewusst kein
// Include von Firmware-Headern und kein generierter Code: dieses Projekt
// haelt die Spezifikation als eigene, saubere constexpr-Tabelle.
// Bei Protokollaenderungen ZUERST dort abgleichen.
//
// Ergaenzung gegenueber der Server-META: die MENGE der erlaubten Antworten.
// Ein einzelnes response-Feld reicht nicht, weil ota_check semantisch mit
// ota_none ODER ota_available beantwortet werden darf (Konzept §3.5/§4 D).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fountainer::protocol {

// Envelope-Version "v": 2 fuer regulaere Nachrichten, 1 fuer die
// Handshake-Familie (hello, hello_ack, protocol_mismatch).
inline constexpr int kWireVersion = 2;
inline constexpr int kHandshakeVersion = 1;

// Harte Empfangsgrenze der Firmware fuer EINEN Textframe
// (LOCAL_MAX_FRAME_SIZE, local_buffer_pool.h) — groessere Frames beenden die
// Session. Teil des Wire-Vertrags, deshalb hier und nicht im Transport.
inline constexpr std::size_t kMaxControlFrameBytes = 4096;
// Im hello_ack ausgehandeltes Auth-Verfahren und sein Geltungsbereich,
// sowie der Nachrichtentyp, mit dem das Geraet seinen Session-Proof (erster
// signierter Frame) ueblicherweise liefert.
inline constexpr std::string_view kAuthScheme = "hmac-sha256";
inline constexpr std::string_view kAuthScope = "control";
inline constexpr std::string_view kSessionProofMsg = "ota_check";

// Richtung aus Sicht des Fountain-Protokolls: c2s = Geraet -> Fountain-Server
// (also Geraet -> DIESES Programm; Rolleninversion, Konzept §3.1).
enum class Direction { C2s, S2c };

// Signaturpflicht eines Nachrichtentyps laut META: None = unsigniert,
// Session = Session-Proof des Geraets, Control = HMAC-signierte
// Control-Nachricht (alle von uns gesendeten Control-Typen werden signiert).
enum class AuthLevel { None, Session, Control };

// Eine Zeile der Nachrichtentabelle. request = Typ erwartet eine Antwort;
// responses/response_count nennen die dafuer erlaubten Antworttypen.
struct MessageMeta {
    std::string_view name;
    Direction direction;
    int wire;                     // 1 = Handshake-Familie, sonst 2
    AuthLevel auth;
    bool request;
    std::array<std::string_view, 2> responses;   // erlaubte Antworttypen
    std::uint8_t response_count;

    // true, wenn type einer der erlaubten Antworttypen ist (bei
    // response_count == 0 immer false).
    [[nodiscard]] constexpr bool accepts_response(std::string_view type) const
    {
        for (std::uint8_t i = 0; i < response_count; ++i) {
            if (responses[i] == type) return true;
        }
        return false;
    }
};

// Die Tabelle selbst. Spalten: Name, Richtung, Wire-Version, Auth-Stufe,
// Request-Flag, erlaubte Antworten, Anzahl der Antworten.
inline constexpr std::array<MessageMeta, 22> kMessages = {{
    {"hello",             Direction::C2s, 1, AuthLevel::None,    true,  {"hello_ack", ""},                 1},
    {"hello_ack",         Direction::S2c, 1, AuthLevel::None,    false, {"", ""},                          0},
    {"protocol_mismatch", Direction::C2s, 1, AuthLevel::None,    false, {"", ""},                          0},
    {"ota_check",         Direction::C2s, 2, AuthLevel::Session, true,  {"ota_none", "ota_available"},     2},
    {"ota_available",     Direction::S2c, 2, AuthLevel::Control, false, {"ota_status", ""},                1},
    {"ota_none",          Direction::S2c, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"ota_cancel",        Direction::S2c, 2, AuthLevel::Control, false, {"ota_status", ""},                1},
    {"ota_status",        Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"heartbeat",         Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"dp_report",         Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"dp_read",           Direction::S2c, 2, AuthLevel::None,    true,  {"dp_report", ""},                 1},
    {"dp_write",          Direction::S2c, 2, AuthLevel::Control, true,  {"dp_write_result", ""},           1},
    {"dp_write_result",   Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"command",           Direction::S2c, 2, AuthLevel::Control, true,  {"command_result", ""},            1},
    {"command_result",    Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"error_report",      Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"device_alert",      Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"log_read",          Direction::S2c, 2, AuthLevel::Control, true,  {"log_batch", ""},                 1},
    {"log_batch",         Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
    {"log_read_prev",     Direction::S2c, 2, AuthLevel::Control, true,  {"log_batch", ""},                 1},
    {"log_ack_prev",      Direction::S2c, 2, AuthLevel::Control, true,  {"log_ack_result", ""},            1},
    {"log_ack_result",    Direction::C2s, 2, AuthLevel::None,    false, {"", ""},                          0},
}};

// nullptr, wenn der Typ unbekannt ist (unbekannte Typen werden im Betrieb
// ignoriert — Vorwaertskompatibilitaet).
constexpr const MessageMeta* find_meta(std::string_view name)
{
    for (const auto& meta : kMessages) {
        if (meta.name == name) {
            return &meta;
        }
    }
    return nullptr;
}

}  // namespace fountainer::protocol
