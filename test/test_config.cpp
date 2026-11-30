// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Konfigurationstests (Konzept §60): jede Verletzung der Startvalidierung
// muss beim Laden auffallen, nicht erst beim Verbindungsversuch.
#include "fountainer/config.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>

namespace fs = std::filesystem;

using fountainer::load_config;

namespace {

// Legt ein Testverzeichnis mit Dummy-Zertifikatsdateien und einer
// client.json an und raeumt es am Testende wieder ab.
class ConfigFixture
{
public:
    ConfigFixture()
        : dir_(fs::temp_directory_path() /
               ("fountainer_config_test_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this))))
    {
        fs::create_directories(dir_);

        touch("ca.crt");
        touch("client.crt");
        touch("client.key");
    }

    ~ConfigFixture()
    {
        std::error_code ignored;
        fs::remove_all(dir_, ignored);
    }

    // Absoluter Pfad einer Datei im Testverzeichnis (muss nicht existieren).
    std::string path(const std::string& name) const
    {
        return (dir_ / name).string();
    }

    // Schreibt den JSON-Text als client.json (ueberschreibt eine fruehere)
    // und liefert deren Pfad fuer load_config.
    std::string write_config(const std::string& json)
    {
        const auto file = path("client.json");

        std::ofstream stream(file);
        stream << json;

        return file;
    }

    // Gueltiger tls-Block als Baustein
    std::string tls_block() const
    {
        return R"("tls": {
            "ca_file": ")" + path("ca.crt") + R"(",
            "client_cert_file": ")" + path("client.crt") + R"(",
            "client_key_file": ")" + path("client.key") + R"("
        })";
    }

private:
    // Legt eine Datei mit Dummy-Inhalt an; die Validierung prueft nur die
    // Existenz, nicht den Inhalt.
    void touch(const std::string& name)
    {
        std::ofstream stream(path(name));
        stream << "dummy\n";
    }

    // Eigenes Temp-Verzeichnis pro Fixture (Objektadresse im Namen).
    fs::path dir_;
};

}  // namespace

// Minimale Konfiguration (nur Host und tls-Block): laedt ohne Fehler und
// fuellt alles Uebrige mit den Defaults (Port 4443, Pfad /ws, Subprotokoll
// fountain, Peer-Pruefung und mTLS an, Hostname-Pruefung auto, Reconnect
// 1..30 s, Connect-Timeout 10 s, Loglevel info).
TEST_CASE("valid configuration loads with defaults")
{
    ConfigFixture fx;

    const auto config = load_config(fx.write_config(
        R"({ "device": { "host": "192.0.2.10" }, )" + fx.tls_block() +
        "}"));

    CHECK(config.device.host == "192.0.2.10");
    CHECK(config.device.port == 4443);
    CHECK(config.device.path == "/ws");
    CHECK(config.device.subprotocol == "fountain");

    CHECK(config.tls.verify_peer);
    CHECK(config.tls.use_mtls);
    CHECK(config.tls.verify_hostname == "auto");

    CHECK(config.connection.auto_reconnect);
    CHECK(config.connection.connect_timeout == std::chrono::seconds(10));
    CHECK(config.connection.reconnect_initial == std::chrono::seconds(1));
    CHECK(config.connection.reconnect_max == std::chrono::seconds(30));

    CHECK(config.logging.level == "info");
}

// Pfad auf eine nicht vorhandene Datei: load_config wirft runtime_error.
TEST_CASE("missing config file fails")
{
    CHECK_THROWS_AS(load_config("/nonexistent/client.json"),
                    std::runtime_error);
}

// Syntaktisch kaputtes JSON: der Parserfehler kommt als runtime_error
// heraus, nicht als Ausnahme der JSON-Bibliothek.
TEST_CASE("invalid JSON fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(load_config(fx.write_config("{ not json")),
                    std::runtime_error);
}

// device-Block ohne host (nur Port): ohne Ziel wird die Konfiguration
// abgelehnt.
TEST_CASE("missing host fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "port": 4443 }, )" + fx.tls_block() + "}")),
        std::runtime_error);
}

// Port 0 liegt im Wertebereich, ist aber kein gueltiges Verbindungsziel
// und wird von der Validierung abgelehnt.
TEST_CASE("port 0 fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "port": 0 }, )" + fx.tls_block() +
            "}")),
        std::runtime_error);
}

// Ein Port ausserhalb von 0..65535 wird abgelehnt, statt beim Cast auf
// 16 Bit stillschweigend abgeschnitten zu werden (70000 waere sonst 4464).
TEST_CASE("port outside the 16-bit range fails")
{
    ConfigFixture fx;

    for (const char* port : {"70000", "-1"}) {
        CHECK_THROWS_AS(
            load_config(fx.write_config(
                R"({ "device": { "host": "h", "port": )" + std::string(port) +
                " }, " + fx.tls_block() + "}")),
            std::runtime_error);
    }
}

// Ein Wert vom falschen JSON-Typ (Port als String) kommt ebenfalls als
// runtime_error heraus, nicht als Ausnahme der JSON-Bibliothek.
TEST_CASE("wrongly typed value fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "port": "4443" }, )" + fx.tls_block() +
            "}")),
        std::runtime_error);
}

// WebSocket-Pfad "ws" ohne fuehrenden Schraegstrich: nur absolute Pfade
// sind erlaubt.
TEST_CASE("relative websocket path fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "path": "ws" }, )" +
            fx.tls_block() + "}")),
        std::runtime_error);
}

// ca_file zeigt auf eine nicht vorhandene Datei, verify_peer steht auf dem
// Default (an): die Peer-Pruefung waere nicht moeglich, also Fehler.
TEST_CASE("missing CA file fails when verify_peer is on")
{
    ConfigFixture fx;

    const auto json = R"({
        "device": { "host": "h" },
        "tls": {
            "ca_file": ")" + fx.path("missing.crt") + R"(",
            "client_cert_file": ")" + fx.path("client.crt") + R"(",
            "client_key_file": ")" + fx.path("client.key") + R"("
        }
    })";

    CHECK_THROWS_AS(load_config(fx.write_config(json)), std::runtime_error);
}

// tls-Block ohne client_cert_file bei use_mtls im Default (an): mTLS
// braucht das Client-Zertifikat, also Fehler.
TEST_CASE("missing client certificate fails when mTLS is on")
{
    ConfigFixture fx;

    const auto json = R"({
        "device": { "host": "h" },
        "tls": {
            "ca_file": ")" + fx.path("ca.crt") + R"(",
            "client_key_file": ")" + fx.path("client.key") + R"("
        }
    })";

    CHECK_THROWS_AS(load_config(fx.write_config(json)), std::runtime_error);
}

// Wie zuvor, aber es fehlt client_key_file: auch der private Schluessel
// ist bei mTLS Pflicht.
TEST_CASE("missing client key fails when mTLS is on")
{
    ConfigFixture fx;

    const auto json = R"({
        "device": { "host": "h" },
        "tls": {
            "ca_file": ")" + fx.path("ca.crt") + R"(",
            "client_cert_file": ")" + fx.path("client.crt") + R"("
        }
    })";

    CHECK_THROWS_AS(load_config(fx.write_config(json)), std::runtime_error);
}

// use_mtls ausdruecklich false und nur eine CA-Datei: Zertifikat und
// Schluessel des Clients werden dann nicht verlangt, die Konfiguration laedt.
TEST_CASE("mTLS off does not require client certificate")
{
    ConfigFixture fx;

    const auto json = R"({
        "device": { "host": "h" },
        "tls": {
            "ca_file": ")" + fx.path("ca.crt") + R"(",
            "use_mtls": false
        }
    })";

    CHECK_NOTHROW(load_config(fx.write_config(json)));
}

// verify_hostname darf (abwaertskompatibel) ein JSON-Bool sein: true/false
// werden zu "on"/"off"; der String "auto" bleibt, ein unbekannter String
// ("maybe") wird abgelehnt.
TEST_CASE("verify_hostname accepts bool and tri-state strings")
{
    ConfigFixture fx;

    // Gueltige Konfiguration mit dem rohen JSON-Wert fuer verify_hostname.
    const auto with_verify = [&fx](const std::string& value) {
        return R"({ "device": { "host": "h" }, "tls": {
            "ca_file": ")" + fx.path("ca.crt") + R"(",
            "client_cert_file": ")" + fx.path("client.crt") + R"(",
            "client_key_file": ")" + fx.path("client.key") + R"(",
            "verify_hostname": )" + value + "} }";
    };

    CHECK(load_config(fx.write_config(with_verify("true")))
              .tls.verify_hostname == "on");
    CHECK(load_config(fx.write_config(with_verify("false")))
              .tls.verify_hostname == "off");
    CHECK(load_config(fx.write_config(with_verify("\"auto\"")))
              .tls.verify_hostname == "auto");

    CHECK_THROWS_AS(load_config(fx.write_config(with_verify("\"maybe\""))),
                    std::runtime_error);
}

// connect_timeout_s = 0: ein Verbindungsversuch ohne Zeitbudget ist
// unzulaessig, der Wert muss groesser als 0 sein.
TEST_CASE("zero timeout fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "connection": { "connect_timeout_s": 0 } })")),
        std::runtime_error);
}

// Reconnect-Backoff mit Obergrenze (5 s) unter dem Startwert (10 s) ist
// widerspruechlich und wird abgelehnt.
TEST_CASE("reconnect_max below reconnect_initial fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "connection": {
                "reconnect_initial_s": 10, "reconnect_max_s": 5 } })")),
        std::runtime_error);
}

// logging.level "loud" gehoert nicht zu trace|debug|info|warn|error und
// wird abgelehnt.
TEST_CASE("unknown log level fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "logging": { "level": "loud" } })")),
        std::runtime_error);
}

// Ohne fountain-Abschnitt ist die Konfiguration gueltig, die
// Protokollschicht bleibt aber abgeschaltet (fountain.enabled == false).
TEST_CASE("fountain section absent -> protocol layer disabled")
{
    ConfigFixture fx;

    const auto config = load_config(fx.write_config(
        R"({ "device": { "host": "h" }, )" + fx.tls_block() + " }"));

    CHECK_FALSE(config.fountain.enabled);
}

// fountain-Abschnitt mit device_id, serial und vorhandener Schluesseldatei:
// die Protokollschicht ist aktiv, die Angaben werden uebernommen, kid ("1")
// und Handshake-Timeout (15 s) kommen aus den Defaults.
TEST_CASE("fountain section is parsed with defaults")
{
    ConfigFixture fx;

    {
        std::ofstream key(fx.path("hmac.key"));
        key << "000102030405060708090a0b0c0d0e0f"
               "101112131415161718191a1b1c1d1e1f\n";
    }

    const auto config = load_config(fx.write_config(
        R"({ "device": { "host": "h" }, )" + fx.tls_block() +
        R"(, "fountain": {
            "device_id": "esp32-test01",
            "serial": "0000000000000F01",
            "hmac_key_file": ")" + fx.path("hmac.key") + R"("
        } })"));

    CHECK(config.fountain.enabled);
    CHECK(config.fountain.device_id == "esp32-test01");
    CHECK(config.fountain.serial == "0000000000000F01");
    CHECK(config.fountain.kid == "1");
    CHECK(config.fountain.handshake_timeout == std::chrono::seconds(15));
}

// Zwei unvollstaendige fountain-Abschnitte: erst mit vorhandener
// Schluesseldatei, aber ohne device_id; dann mit device_id, aber einem
// hmac_key_file, das nicht existiert. Beide werden beim Laden abgelehnt.
TEST_CASE("fountain section without device_id or key file fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "fountain": { "hmac_key_file": ")" + fx.path("ca.crt") +
            R"(" } })")),
        std::runtime_error);

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "fountain": {
                "device_id": "esp32-test01",
                "hmac_key_file": ")" + fx.path("missing.key") + R"("
            } })")),
        std::runtime_error);
}

// idle_timeout_s: ohne Angabe 60 s; 0 ist erlaubt und schaltet den
// Keepalive ab; ein negativer Wert wird abgelehnt.
TEST_CASE("idle_timeout defaults to 60s, 0 disables, negative fails")
{
    ConfigFixture fx;

    CHECK(load_config(fx.write_config(
              R"({ "device": { "host": "h" }, )" + fx.tls_block() + " }"))
              .connection.idle_timeout == std::chrono::seconds(60));

    CHECK(load_config(fx.write_config(
              R"({ "device": { "host": "h" }, )" + fx.tls_block() +
              R"(, "connection": { "idle_timeout_s": 0 } })"))
              .connection.idle_timeout == std::chrono::seconds(0));

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "connection": { "idle_timeout_s": -5 } })")),
        std::runtime_error);
}

// fountain.sequence mit zwei Schritten: der erste ohne delay_ms/timeout_s
// erhaelt die Defaults (0 ms, 10 s), der zweite behaelt seine Angaben; Typ
// und Body werden unveraendert uebernommen, ebenso loop = true.
TEST_CASE("fountain sequence is parsed with per-step defaults")
{
    ConfigFixture fx;
    {
        std::ofstream key(fx.path("hmac.key"));
        key << "000102030405060708090a0b0c0d0e0f"
               "101112131415161718191a1b1c1d1e1f\n";
    }

    const auto config = load_config(fx.write_config(
        R"({ "device": { "host": "h" }, )" + fx.tls_block() +
        R"(, "fountain": {
            "device_id": "esp32-test01",
            "hmac_key_file": ")" + fx.path("hmac.key") + R"(",
            "loop": true,
            "sequence": [
                { "type": "dp_read", "body": { "names": [] } },
                { "type": "dp_write", "body": { "dp": { "Fon_Event_Label": 3 } },
                  "delay_ms": 500, "timeout_s": 4 }
            ]
        } })"));

    REQUIRE(config.fountain.enabled);
    CHECK(config.fountain.loop);
    REQUIRE(config.fountain.sequence.size() == 2);

    const auto& s0 = config.fountain.sequence[0];
    CHECK(s0.type == "dp_read");
    CHECK(s0.delay == std::chrono::milliseconds(0));      // default
    CHECK(s0.timeout == std::chrono::seconds(10));         // default
    CHECK(s0.body.at("names").empty());

    const auto& s1 = config.fountain.sequence[1];
    CHECK(s1.type == "dp_write");
    CHECK(s1.delay == std::chrono::milliseconds(500));
    CHECK(s1.timeout == std::chrono::seconds(4));
    CHECK(s1.body.at("dp").at("Fon_Event_Label") == 3);
}

// Ein Sequenzschritt mit einem Nachrichtentyp, den die Protokolltabelle
// nicht kennt, faellt schon beim Laden auf, nicht erst beim Senden.
TEST_CASE("fountain sequence with unknown message type fails")
{
    ConfigFixture fx;
    {
        std::ofstream key(fx.path("hmac.key"));
        key << "000102030405060708090a0b0c0d0e0f"
               "101112131415161718191a1b1c1d1e1f\n";
    }

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "fountain": {
                "device_id": "esp32-test01",
                "hmac_key_file": ")" + fx.path("hmac.key") + R"(",
                "sequence": [ { "type": "definitely_not_real" } ]
            } })")),
        std::runtime_error);
}

// Negative Wartezeiten und nicht positive Timeouts in fountain.sequence sind
// Konfigurationsfehler und fallen beim Laden auf, nicht erst im Skriptlauf.
TEST_CASE("fountain sequence rejects negative delays and non-positive timeouts")
{
    ConfigFixture fx;
    {
        std::ofstream key(fx.path("hmac.key"));
        key << "000102030405060708090a0b0c0d0e0f"
               "101112131415161718191a1b1c1d1e1f\n";
    }
    const auto with_step = [&](const std::string& step) {
        return fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "fountain": { "device_id": "esp32-test01", "hmac_key_file": ")" +
            fx.path("hmac.key") + R"(", "sequence": [ )" + step + R"( ] } })");
    };

    CHECK_THROWS_AS(load_config(with_step(R"({ "type": "dp_read", "delay_ms": -1 })")),
                    std::runtime_error);
    CHECK_THROWS_AS(load_config(with_step(R"({ "type": "dp_read", "timeout_s": 0 })")),
                    std::runtime_error);
    CHECK_NOTHROW(load_config(with_step(R"({ "type": "dp_read", "delay_ms": 0, "timeout_s": 1 })")));
}

// make_client() uebersetzt die Konfiguration in einen eingerichteten Client:
// mTLS mit den drei Dateien, bei einer IP-Adresse und verify_hostname "auto"
// nur Kettenpruefung, erwartete device_id sowie Timeouts und Reconnect aus
// der Datei. Mit use_mtls=false gibt es kein Client-Zertifikat, mit einem
// DNS-Namen wird dieser mitgeprueft. Fehlt die Schluesseldatei, scheitert
// der Bau statt erst die Verbindung.
TEST_CASE("make_client builds a configured client from the configuration")
{
    using namespace fountainer;
    ConfigFixture fx;
    {
        std::ofstream key(fx.path("hmac.key"));
        key << "000102030405060708090a0b0c0d0e0f"
               "101112131415161718191a1b1c1d1e1f\n";
    }

    Config config;
    config.device.host = "192.0.2.10";
    config.tls.ca_file = fx.path("ca.crt");
    config.tls.client_cert_file = fx.path("client.crt");
    config.tls.client_key_file = fx.path("client.key");
    config.connection.connect_timeout = std::chrono::seconds{7};
    config.connection.auto_reconnect = false;
    config.fountain.device_id = "esp32-test";
    config.fountain.hmac_key_file = fx.path("hmac.key");
    config.fountain.handshake_timeout = std::chrono::seconds{9};

    SECTION("mutual TLS, IP address: chain-only verification")
    {
        auto client = make_client(config);
        REQUIRE(client.has_value());
        const auto* tls = client->security().tls();
        REQUIRE(tls != nullptr);
        CHECK(tls->uses_mutual_tls());
        CHECK(tls->identity_policy() == EndpointIdentityPolicy::VerifyCertificateChainOnly);
        CHECK(client->security().expected_device_id() == "esp32-test");
        CHECK(client->options().connect_timeout == std::chrono::seconds{7});
        CHECK(client->options().handshake_timeout == std::chrono::seconds{9});
        CHECK_FALSE(client->options().reconnect.enabled);
    }
    SECTION("use_mtls off, DNS name: no client certificate, name is verified")
    {
        config.device.host = "pump.example";
        config.tls.use_mtls = false;
        auto client = make_client(config);
        REQUIRE(client.has_value());
        const auto* tls = client->security().tls();
        REQUIRE(tls != nullptr);
        CHECK_FALSE(tls->uses_mutual_tls());
        CHECK(tls->identity_policy() == EndpointIdentityPolicy::VerifyDnsName);
    }
    SECTION("verify_peer off is passed on as the unsafe option")
    {
        config.tls.verify_peer = false;
        auto client = make_client(config);
        REQUIRE(client.has_value());
        CHECK(client->security().tls()->unsafe().disable_peer_verification);
    }
    SECTION("missing key file fails the build")
    {
        config.fountain.hmac_key_file = fx.path("missing.key");
        CHECK_FALSE(make_client(config).has_value());
    }
}
