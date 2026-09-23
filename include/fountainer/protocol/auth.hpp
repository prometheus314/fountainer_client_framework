// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Fountain-v2.2-Nachrichtenauthentisierung (HMAC-SHA256) — Spiegel der
// normativen Server-Seite fountain_proto/auth.py, verankert am Golden
// Vector (tests/test_auth_golden.py bzw. test/test_auth.cpp hier).
// Der Schluessel darf NIE geloggt oder in Fehlermeldungen zitiert werden.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/protocol/fountain_messages.hpp>

namespace fountainer::protocol {

// Envelope-Felder, die NICHT in den kanonischen Body eingehen.
inline constexpr std::array<std::string_view, 7> kEnvelopeFields =
    {"v", "type", "serial", "ts", "msg_id", "in_reply_to", "auth"};

// Pro Session konstante Auth-Parameter (Nonces kommen aus dem Handshake).
struct AuthContext {
    std::vector<std::uint8_t> key;    // 32 Bytes
    std::string kid;
    std::string device_id;
    std::string server_nonce;         // base64, von UNS erzeugt
    std::string client_nonce;         // base64, aus dem hello des Geraets
};

nlohmann::json canonical_body(const nlohmann::json& msg);
std::string body_hash_hex(const nlohmann::json& msg);

// 13 Felder, 0x1F-separiert, exakte Reihenfolge (AUTH-CONTRACT D.1).
std::string mac_input(const nlohmann::json& msg, const AuthContext& ctx,
                      Direction dir, std::string_view kid, std::int64_t seq);

// base64(HMAC-SHA256(key, raw)[0..15])
std::string compute_mac(const std::vector<std::uint8_t>& key,
                        std::string_view raw);

// Setzt msg["auth"] = {kid, seq, mac}.
void sign(nlohmann::json& msg, const AuthContext& ctx, std::int64_t seq,
          Direction dir);

struct VerifyResult {
    bool ok;
    std::string reason;   // "ok" | "missing_auth" | "kid_mismatch" |
                          // "bad_seq" | "mac_mismatch"
};

// Prueft nur Integritaet/Authentizitaet; Anti-Replay ist Sache von AntiReplay.
VerifyResult verify(const nlohmann::json& msg, const AuthContext& ctx,
                    Direction dir);

// Streng steigender Sequenzzaehler pro (Session, Richtung); Reset = neue
// Instanz pro Verbindung.
class AntiReplay {
public:
    bool check(std::int64_t seq)
    {
        if (seq <= last_) {
            return false;
        }
        last_ = seq;
        return true;
    }

    std::int64_t last() const { return last_; }

private:
    std::int64_t last_ = 0;
};

// Liest 64 Hex-Zeichen (+ optionaler Whitespace) -> 32 Bytes. Wirft
// std::runtime_error OHNE Schluesselinhalt in der Meldung.
std::vector<std::uint8_t> load_hmac_key_file(const std::string& path);

}  // namespace fountainer::protocol
