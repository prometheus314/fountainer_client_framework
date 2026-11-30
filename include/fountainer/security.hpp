// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Security configuration (concept §9). TLS/mTLS secures the transport and
// authenticates us by client certificate; the Fountain HMAC authenticates
// control messages INSIDE the session (device ID, KID, nonces, sequence).
// No silent "insecure": whoever turns off the hostname check says so
// explicitly (EndpointIdentityPolicy).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fountainer/result.hpp>

namespace fountainer {

enum class EndpointIdentityPolicy {
    // Verify certificate chain AND DNS name/IP SAN (default).
    VerifyDnsName,
    // Verify only the chain against the private CA. Legitimate for devices
    // with a dynamic DHCP IP and no IP SAN — but it must be intentional.
    VerifyCertificateChainOnly,
};

// Deliberately given an ugly name: development only, never the default.
struct UnsafeTlsOptions {
    // Unverified, the connection is worthless against active attackers.
    bool disable_peer_verification = false;
};

// Pure value type: the factories read nothing; only validate() or the
// setup of the TLS context accesses the files.
class TlsCredentials {
public:
    // Usual case for local maintenance access (private CA, client certificate).
    static TlsCredentials mutual_tls(
        std::string ca_file, std::string client_certificate_file,
        std::string client_key_file,
        EndpointIdentityPolicy policy = EndpointIdentityPolicy::VerifyDnsName);

    // For other peers — the firmware's local server requires mTLS.
    static TlsCredentials server_only(
        std::string ca_file,
        EndpointIdentityPolicy policy = EndpointIdentityPolicy::VerifyDnsName);

    [[nodiscard]] const std::string& ca_file() const noexcept { return ca_file_; }
    [[nodiscard]] const std::string& certificate_file() const noexcept
    {
        return certificate_file_;
    }
    [[nodiscard]] const std::string& key_file() const noexcept { return key_file_; }
    [[nodiscard]] bool uses_mutual_tls() const noexcept
    {
        return !certificate_file_.empty();
    }
    [[nodiscard]] EndpointIdentityPolicy identity_policy() const noexcept
    {
        return policy_;
    }
    [[nodiscard]] const UnsafeTlsOptions& unsafe() const noexcept { return unsafe_; }

    // With disable_peer_verification, validate() no longer requires a CA file.
    TlsCredentials& set_unsafe_options(UnsafeTlsOptions options)
    {
        unsafe_ = options;
        return *this;
    }

    // Errors: MissingCredentials (empty path) or FileNotReadable. The file
    // contents are not checked here.
    [[nodiscard]] Status validate() const;

private:
    std::string ca_file_;
    std::string certificate_file_;
    std::string key_file_;
    EndpointIdentityPolicy policy_ = EndpointIdentityPolicy::VerifyDnsName;
    UnsafeTlsOptions unsafe_{};
};

// 32-byte key, zeroized on destruction.
class HmacKey {
public:
    HmacKey() = default;
    // Unchecked; HmacCredentials::from_hex()/from_file() ensure 32 bytes.
    explicit HmacKey(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}
    // OPENSSL_cleanse.
    ~HmacKey();

    // Each copy holds (and wipes) its own buffer.
    HmacKey(const HmacKey&) = default;
    HmacKey& operator=(const HmacKey&) = default;
    HmacKey(HmacKey&&) = default;
    HmacKey& operator=(HmacKey&&) = default;

    // Raw key material — never log it or quote it in messages.
    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept
    {
        return bytes_;
    }
    [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }

private:
    std::vector<std::uint8_t> bytes_;
};

// Can only be created via the factories, which check format and length.
class HmacCredentials {
public:
    // 64 hex digits from a file (mode 0600, never in the repo). Errors:
    // FileNotReadable, else as from_hex(); the message never names the content.
    static Result<HmacCredentials> from_file(std::string kid, const std::string& path);
    // Exactly 64 hex digits (whitespace is skipped); otherwise, or with an
    // empty kid -> Configuration/MissingCredentials.
    static Result<HmacCredentials> from_hex(std::string kid, std::string_view hex);

    [[nodiscard]] const std::string& kid() const noexcept { return kid_; }
    [[nodiscard]] const HmacKey& key() const noexcept { return key_; }

private:
    HmacCredentials(std::string kid, HmacKey key)
        : kid_(std::move(kid)), key_(std::move(key))
    {
    }

    std::string kid_;
    HmacKey key_;
};

// Backend extension (concept §9.3): multiple devices, KID rotation, keys
// from DB/vault. The local client uses FixedCredentialProvider.
class CredentialProvider {
public:
    virtual ~CredentialProvider() = default;

    // Called on hello; an error rejects the handshake with auth_required.
    virtual Result<HmacKey> resolve(std::string_view device_id,
                                    std::string_view kid) = 0;
};

class FixedCredentialProvider final : public CredentialProvider {
public:
    // expected_device_id empty = accept any identity.
    FixedCredentialProvider(std::string kid, HmacKey key,
                            std::string expected_device_id = {});

    // Errors (domain Authentication): AuthRejected on a differing device_id,
    // UnknownKeyId on a different kid.
    Result<HmacKey> resolve(std::string_view device_id,
                            std::string_view kid) override;

private:
    std::string kid_;
    HmacKey key_;
    std::string expected_device_id_;
};

class SecurityConfiguration {
public:
    // For all three setters: locked (connected) -> InvalidState.

    // The files are checked immediately; on an error the previous setting
    // stays in place.
    Status set_tls(TlsCredentials credentials);
    // Replaces a previously set provider (FixedCredentialProvider).
    Status set_hmac(HmacCredentials credentials);
    // nullptr -> MissingCredentials.
    Status set_credential_provider(std::shared_ptr<CredentialProvider> provider);

    // Empty = no check. Not locked; takes effect from the next session.
    void set_expected_device_id(std::string device_id);

    // nullptr until set_tls() has succeeded.
    [[nodiscard]] const TlsCredentials* tls() const noexcept
    {
        return has_tls_ ? &tls_ : nullptr;
    }
    [[nodiscard]] const std::shared_ptr<CredentialProvider>& credentials() const noexcept
    {
        return provider_;
    }
    // Empty if only a custom provider was set.
    [[nodiscard]] const std::string& kid() const noexcept { return kid_; }
    [[nodiscard]] const std::string& expected_device_id() const noexcept
    {
        return expected_device_id_;
    }

    // After connect() security parameters must no longer change silently
    // (concept §8.3) — the client locks them with lock().
    void lock() noexcept { locked_ = true; }
    void unlock() noexcept { locked_ = false; }
    [[nodiscard]] bool locked() const noexcept { return locked_; }

    // require_tls = false only with a custom transport factory (tests/backend).
    // Errors: MissingCredentials without TLS (if required) or without provider;
    // TLS files that are set are checked again.
    [[nodiscard]] Status validate(bool require_tls = true) const;

private:
    TlsCredentials tls_;
    bool has_tls_ = false;
    std::shared_ptr<CredentialProvider> provider_;
    std::string kid_;
    std::string expected_device_id_;
    bool locked_ = false;
};

}  // namespace fountainer
