// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// SecurityConfiguration, TLS/HMAC credentials and FixedCredentialProvider.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

#include <fountainer/security.hpp>

using namespace fountainer;
namespace fs = std::filesystem;

namespace {

// Test key (not a secret) as 64 hex characters: bytes 0x00..0x1f.
constexpr const char* kHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

// Temp directory for the duration of a test; file() creates a file in it.
struct TempDir {
    fs::path dir = fs::temp_directory_path() / "fountainer_security_test";
    TempDir() { fs::create_directories(dir); }
    ~TempDir() { std::error_code ignored; fs::remove_all(dir, ignored); }
    std::string file(const char* name, const std::string& content)
    {
        const auto path = (dir / name).string();
        std::ofstream(path) << content;
        return path;
    }
};

}  // namespace

TEST_CASE("HmacCredentials::from_hex accepts 64 hex digits in any case and with whitespace")
{
    auto plain = HmacCredentials::from_hex("1", kHex);
    REQUIRE(plain.has_value());
    CHECK(plain->kid() == "1");
    CHECK(plain->key().bytes().size() == 32);
    CHECK(plain->key().bytes()[0] == 0x00);
    CHECK(plain->key().bytes()[31] == 0x1f);

    std::string upper = kHex;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    auto upper_result = HmacCredentials::from_hex("1", upper);
    REQUIRE(upper_result.has_value());
    CHECK(upper_result->key().bytes() == plain->key().bytes());

    auto spaced = HmacCredentials::from_hex("1", "  " + std::string(kHex, 32) + "\n" + std::string(kHex + 32) + "\n");
    REQUIRE(spaced.has_value());
    CHECK(spaced->key().bytes() == plain->key().bytes());
}

// The error message must not quote the key material.
TEST_CASE("HmacCredentials::from_hex rejects bad input without quoting the key")
{
    auto short_key = HmacCredentials::from_hex("1", "0011");
    REQUIRE_FALSE(short_key.has_value());
    CHECK(short_key.error().code == ErrorCode::MissingCredentials);
    CHECK(short_key.error().message.find("0011") == std::string::npos);

    auto odd = HmacCredentials::from_hex("1", std::string(kHex) + "a");
    CHECK_FALSE(odd.has_value());

    std::string bad = kHex;
    bad[5] = 'z';
    auto non_hex = HmacCredentials::from_hex("1", bad);
    REQUIRE_FALSE(non_hex.has_value());
    CHECK(non_hex.error().message.find(kHex) == std::string::npos);
    CHECK(non_hex.error().message.find("non-hex") != std::string::npos);

    auto no_kid = HmacCredentials::from_hex("", kHex);
    REQUIRE_FALSE(no_kid.has_value());
    CHECK(no_kid.error().code == ErrorCode::MissingCredentials);

    auto too_long = HmacCredentials::from_hex("1", std::string(kHex) + "00");
    CHECK_FALSE(too_long.has_value());
}

TEST_CASE("HmacCredentials::from_file reads the file and names it on failure")
{
    TempDir tmp;
    auto good = HmacCredentials::from_file("7", tmp.file("ok.hmac", std::string(kHex) + "\n"));
    REQUIRE(good.has_value());
    CHECK(good->kid() == "7");

    auto missing = HmacCredentials::from_file("1", (tmp.dir / "missing.hmac").string());
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == ErrorCode::FileNotReadable);

    const auto bad_path = tmp.file("bad.hmac", "not hex");
    auto bad = HmacCredentials::from_file("1", bad_path);
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().message.find(bad_path) != std::string::npos);
    CHECK(bad.error().message.find("not hex") == std::string::npos);
}

// mTLS needs CA, certificate and key, server_only only the CA.
TEST_CASE("TlsCredentials::validate checks presence and readability per mode")
{
    TempDir tmp;
    const auto ca = tmp.file("ca.pem", "x");
    const auto crt = tmp.file("c.crt", "x");
    const auto key = tmp.file("c.key", "x");

    CHECK(TlsCredentials::mutual_tls(ca, crt, key).validate().has_value());
    CHECK(TlsCredentials::server_only(ca).validate().has_value());

    auto no_ca = TlsCredentials::mutual_tls("", crt, key).validate();
    REQUIRE_FALSE(no_ca.has_value());
    CHECK(no_ca.error().code == ErrorCode::MissingCredentials);

    auto bad_ca = TlsCredentials::mutual_tls((tmp.dir / "nope.pem").string(), crt, key).validate();
    REQUIRE_FALSE(bad_ca.has_value());
    CHECK(bad_ca.error().code == ErrorCode::FileNotReadable);

    auto no_key = TlsCredentials::mutual_tls(ca, crt, "").validate();
    REQUIRE_FALSE(no_key.has_value());
    CHECK(no_key.error().message.find("client_key_file") != std::string::npos);

    auto bad_crt = TlsCredentials::mutual_tls(ca, (tmp.dir / "nope.crt").string(), key).validate();
    REQUIRE_FALSE(bad_crt.has_value());
    CHECK(bad_crt.error().message.find("client_certificate_file") != std::string::npos);

    // Peer verification off: then no CA is needed, client certificate stays mandatory.
    auto unsafe = TlsCredentials::mutual_tls("", crt, key);
    unsafe.set_unsafe_options(UnsafeTlsOptions{.disable_peer_verification = true});
    CHECK(unsafe.validate().has_value());
    CHECK(unsafe.unsafe().disable_peer_verification);

    CHECK(TlsCredentials::mutual_tls(ca, crt, key).uses_mutual_tls());
    CHECK_FALSE(TlsCredentials::server_only(ca).uses_mutual_tls());
    CHECK(TlsCredentials::server_only(ca).identity_policy() == EndpointIdentityPolicy::VerifyDnsName);
    CHECK(TlsCredentials::mutual_tls(ca, crt, key, EndpointIdentityPolicy::VerifyCertificateChainOnly)
              .identity_policy() == EndpointIdentityPolicy::VerifyCertificateChainOnly);
}

TEST_CASE("FixedCredentialProvider resolves only the configured kid and device")
{
    HmacKey key{std::vector<std::uint8_t>(32, 0x11)};
    FixedCredentialProvider any_device("1", key);
    auto resolved = any_device.resolve("esp32-xyz", "1");
    REQUIRE(resolved.has_value());
    CHECK(resolved->bytes() == key.bytes());

    auto wrong_kid = any_device.resolve("esp32-xyz", "2");
    REQUIRE_FALSE(wrong_kid.has_value());
    CHECK(wrong_kid.error().code == ErrorCode::UnknownKeyId);
    CHECK(wrong_kid.error().domain == ErrorDomain::Authentication);

    FixedCredentialProvider bound("1", key, "esp32-abc");
    CHECK(bound.resolve("esp32-abc", "1").has_value());
    auto wrong_device = bound.resolve("esp32-xyz", "1");
    REQUIRE_FALSE(wrong_device.has_value());
    CHECK(wrong_device.error().code == ErrorCode::AuthRejected);
}

TEST_CASE("SecurityConfiguration validates TLS then HMAC and honours the lock")
{
    TempDir tmp;
    const auto ca = tmp.file("ca.pem", "x");
    const auto crt = tmp.file("c.crt", "x");
    const auto key = tmp.file("c.key", "x");

    // Empty configuration: the missing TLS is reported first.
    SecurityConfiguration security;
    auto nothing = security.validate();
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error().code == ErrorCode::MissingCredentials);
    CHECK(nothing.error().message.find("TLS") != std::string::npos);

    // Without the TLS requirement (custom transport) only HMAC is still missing.
    auto relaxed = security.validate(false);
    REQUIRE_FALSE(relaxed.has_value());
    CHECK(relaxed.error().message.find("HMAC") != std::string::npos);

    CHECK(security.set_tls(TlsCredentials::mutual_tls(ca, crt, key)).has_value());
    auto tls_only = security.validate();
    REQUIRE_FALSE(tls_only.has_value());
    CHECK(tls_only.error().message.find("HMAC") != std::string::npos);

    CHECK_FALSE(security.set_tls(TlsCredentials::mutual_tls("", crt, key)).has_value());   // stays valid
    CHECK(security.tls() != nullptr);

    CHECK(security.set_hmac(*HmacCredentials::from_hex("3", kHex)).has_value());
    CHECK(security.kid() == "3");
    CHECK(security.validate().has_value());
    REQUIRE(security.credentials());
    CHECK(security.credentials()->resolve("whatever", "3").has_value());   // without device binding
    CHECK_FALSE(security.credentials()->resolve("whatever", "4").has_value());

    auto null_provider = security.set_credential_provider(nullptr);
    REQUIRE_FALSE(null_provider.has_value());
    CHECK(null_provider.error().code == ErrorCode::MissingCredentials);

    security.set_expected_device_id("esp32-abc");
    CHECK(security.expected_device_id() == "esp32-abc");

    security.lock();
    CHECK(security.locked());
    auto locked_tls = security.set_tls(TlsCredentials::server_only(ca));
    REQUIRE_FALSE(locked_tls.has_value());
    CHECK(locked_tls.error().code == ErrorCode::InvalidState);
    CHECK_FALSE(security.set_hmac(*HmacCredentials::from_hex("9", kHex)).has_value());
    CHECK_FALSE(security.set_credential_provider(std::make_shared<FixedCredentialProvider>("1", HmacKey{})).has_value());
    CHECK(security.kid() == "3");   // nothing changed silently

    security.unlock();
    CHECK(security.set_hmac(*HmacCredentials::from_hex("9", kHex)).has_value());
    CHECK(security.kid() == "9");
}

TEST_CASE("TLS file that vanishes after set_tls is caught by validate")
{
    TempDir tmp;
    const auto ca = tmp.file("ca.pem", "x");
    const auto crt = tmp.file("c.crt", "x");
    const auto key = tmp.file("c.key", "x");
    SecurityConfiguration security;
    REQUIRE(security.set_tls(TlsCredentials::mutual_tls(ca, crt, key)).has_value());
    REQUIRE(security.set_hmac(*HmacCredentials::from_hex("1", kHex)).has_value());
    REQUIRE(security.validate().has_value());

    fs::remove(key);
    auto gone = security.validate();
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error().code == ErrorCode::FileNotReadable);
}
