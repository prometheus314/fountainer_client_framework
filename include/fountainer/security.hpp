// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Sicherheitskonfiguration (Konzept §9). TLS und Fountain-HMAC sind zwei
// getrennte Domaenen:
//
//   TLS/mTLS   verschluesselt den Transport, prueft die Serverkette und
//              authentisiert uns mit einem Client-Zertifikat.
//   HMAC       authentisiert Control-Nachrichten INNERHALB der Session und
//              bindet sie an Device-ID, KID, Nonces und Sequenz.
//
// Grundsatz: kein stilles "unsicher". Wer den Hostname-Check abschaltet,
// sagt das explizit (EndpointIdentityPolicy) — es entsteht nicht mehr aus
// einer "auto"-Heuristik.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <fountainer/result.hpp>

namespace fountainer {

// Wie wird die Identitaet der Gegenstelle geprueft?
enum class EndpointIdentityPolicy {
    // Zertifikatskette UND DNS-Name/IP-SAN pruefen. Default fuer alles, was
    // einen echten Namen hat.
    VerifyDnsName,
    // Nur die Kette gegen die private CA pruefen. Legitim fuer Geraete mit
    // dynamischer DHCP-IP und ohne IP-SAN — muss aber gewollt sein.
    VerifyCertificateChainOnly,
};

// Absichtlich haesslich benannt: nur fuer Entwicklung, nie Default.
struct UnsafeTlsOptions {
    // Serverzertifikat ueberhaupt nicht pruefen. Damit ist die Verbindung
    // gegen aktive Angreifer wertlos.
    bool disable_peer_verification = false;
};

class TlsCredentials {
public:
    // Der Regelfall fuer den lokalen Wartungszugang: private CA + eigenes
    // Client-Zertifikat, Geraete-IP ohne SAN.
    static TlsCredentials mutual_tls(
        std::string ca_file, std::string client_certificate_file,
        std::string client_key_file,
        EndpointIdentityPolicy policy = EndpointIdentityPolicy::VerifyDnsName);

    // Nur Serververifikation (kein Client-Zertifikat). Der lokale Server der
    // Firmware verlangt mTLS — das hier ist fuer andere Gegenstellen.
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

    TlsCredentials& set_unsafe_options(UnsafeTlsOptions options)
    {
        unsafe_ = options;
        return *this;
    }

    // Prueft Vollstaendigkeit und Lesbarkeit der Dateien VOR dem ersten
    // Verbindungsversuch.
    [[nodiscard]] Status validate() const;

private:
    std::string ca_file_;
    std::string certificate_file_;
    std::string key_file_;
    EndpointIdentityPolicy policy_ = EndpointIdentityPolicy::VerifyDnsName;
    UnsafeTlsOptions unsafe_{};
};

// 32-Byte-Schluessel mit Zeroization beim Zerstoeren.
class HmacKey {
public:
    HmacKey() = default;
    explicit HmacKey(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}
    ~HmacKey();

    HmacKey(const HmacKey&) = default;
    HmacKey& operator=(const HmacKey&) = default;
    HmacKey(HmacKey&&) = default;
    HmacKey& operator=(HmacKey&&) = default;

    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept
    {
        return bytes_;
    }
    [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }

private:
    std::vector<std::uint8_t> bytes_;
};

class HmacCredentials {
public:
    // 64 Hex-Zeichen aus einer Datei (Mode 0600, nie im Repo).
    static Result<HmacCredentials> from_file(std::string kid, const std::string& path);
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

// Backend-Erweiterung (Konzept §9.3): mehrere Geraete, KID-Rotation,
// Schluessel aus DB/Vault. Der lokale Client benutzt FixedCredentialProvider.
class CredentialProvider {
public:
    virtual ~CredentialProvider() = default;

    // Wird beim hello aufgerufen, sobald device_id und kid bekannt sind.
    // Fehler ⇒ Handshake wird mit auth_required abgelehnt.
    virtual Result<HmacKey> resolve(std::string_view device_id,
                                    std::string_view kid) = 0;
};

class FixedCredentialProvider final : public CredentialProvider {
public:
    // expected_device_id leer = jede Identitaet akzeptieren (das Geraet ist
    // ohnehin per mTLS authentisiert).
    FixedCredentialProvider(std::string kid, HmacKey key,
                            std::string expected_device_id = {});

    Result<HmacKey> resolve(std::string_view device_id,
                            std::string_view kid) override;

private:
    std::string kid_;
    HmacKey key_;
    std::string expected_device_id_;
};

// Gebuendelte Sicherheitsabsicht eines Clients.
class SecurityConfiguration {
public:
    Status set_tls(TlsCredentials credentials);
    Status set_hmac(HmacCredentials credentials);
    Status set_credential_provider(std::shared_ptr<CredentialProvider> provider);

    // Erwartete Geraeteidentitaet; leer = keine Pruefung.
    void set_expected_device_id(std::string device_id);

    [[nodiscard]] const TlsCredentials* tls() const noexcept
    {
        return has_tls_ ? &tls_ : nullptr;
    }
    [[nodiscard]] const std::shared_ptr<CredentialProvider>& credentials() const noexcept
    {
        return provider_;
    }
    [[nodiscard]] const std::string& kid() const noexcept { return kid_; }
    [[nodiscard]] const std::string& expected_device_id() const noexcept
    {
        return expected_device_id_;
    }

    // Nach connect() duerfen Sicherheitsparameter nicht mehr still wechseln
    // (Konzept §8.3) — der Client sperrt sie.
    void lock() noexcept { locked_ = true; }
    void unlock() noexcept { locked_ = false; }
    [[nodiscard]] bool locked() const noexcept { return locked_; }

    // require_tls = false nur fuer Clients mit eigener Transport-Factory
    // (Tests/Backend) — der lokale Geraeteserver verlangt immer mTLS.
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
