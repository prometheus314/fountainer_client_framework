// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Configuration tests (concept §60): every violation of the startup validation
// must show up on load, not only on the connection attempt.
#include "fountainer/config.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>

namespace fs = std::filesystem;

using fountainer::load_config;

namespace {

// Creates a test directory with dummy certificate files and a
// client.json and cleans it up again at the end of the test.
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

    std::string path(const std::string& name) const
    {
        return (dir_ / name).string();
    }

    // Writes client.json (overwrites an earlier one) and returns the path.
    std::string write_config(const std::string& json)
    {
        const auto file = path("client.json");

        std::ofstream stream(file);
        stream << json;

        return file;
    }

    // Valid tls block as a building block
    std::string tls_block() const
    {
        return R"("tls": {
            "ca_file": ")" + path("ca.crt") + R"(",
            "client_cert_file": ")" + path("client.crt") + R"(",
            "client_key_file": ")" + path("client.key") + R"("
        })";
    }

private:
    // Dummy content suffices: the validation only checks existence.
    void touch(const std::string& name)
    {
        std::ofstream stream(path(name));
        stream << "dummy\n";
    }

    // Separate temp directory per fixture (object address in the name).
    fs::path dir_;
};

}  // namespace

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

TEST_CASE("missing config file fails")
{
    CHECK_THROWS_AS(load_config("/nonexistent/client.json"),
                    std::runtime_error);
}

// The parser error surfaces as a runtime_error, not as a JSON library exception.
TEST_CASE("invalid JSON fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(load_config(fx.write_config("{ not json")),
                    std::runtime_error);
}

TEST_CASE("missing host fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "port": 4443 }, )" + fx.tls_block() + "}")),
        std::runtime_error);
}

TEST_CASE("port 0 fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "port": 0 }, )" + fx.tls_block() +
            "}")),
        std::runtime_error);
}

// No silent truncation in the cast to 16 bits (70000 would otherwise be 4464).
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

TEST_CASE("wrongly typed value fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "port": "4443" }, )" + fx.tls_block() +
            "}")),
        std::runtime_error);
}

TEST_CASE("relative websocket path fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h", "path": "ws" }, )" +
            fx.tls_block() + "}")),
        std::runtime_error);
}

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

// Backward compatible: a JSON bool true/false becomes "on"/"off".
TEST_CASE("verify_hostname accepts bool and tri-state strings")
{
    ConfigFixture fx;

    // Valid configuration with the raw JSON value for verify_hostname.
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

TEST_CASE("zero timeout fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "connection": { "connect_timeout_s": 0 } })")),
        std::runtime_error);
}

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

TEST_CASE("unknown log level fails")
{
    ConfigFixture fx;

    CHECK_THROWS_AS(
        load_config(fx.write_config(
            R"({ "device": { "host": "h" }, )" + fx.tls_block() +
            R"(, "logging": { "level": "loud" } })")),
        std::runtime_error);
}

TEST_CASE("fountain section absent -> protocol layer disabled")
{
    ConfigFixture fx;

    const auto config = load_config(fx.write_config(
        R"({ "device": { "host": "h" }, )" + fx.tls_block() + " }"));

    CHECK_FALSE(config.fountain.enabled);
}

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

// 0 turns the keepalive off.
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

// Shows up on load already, not only on send.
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
