// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// TLS-Zugangsdaten als Dateipfade (CA, optional Client-Zertifikat und -Key)
// plus Identitaetspolicy. Reiner Wertetyp: die Fabriken lesen nichts, erst
// validate() bzw. der Aufbau des TLS-Kontexts greift auf die Dateien zu.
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

    // Pfad der CA-Datei (PEM), gegen die die Serverkette geprueft wird.
    [[nodiscard]] const std::string& ca_file() const noexcept { return ca_file_; }
    // Pfad des Client-Zertifikats; bei server_only() leer.
    [[nodiscard]] const std::string& certificate_file() const noexcept
    {
        return certificate_file_;
    }
    // Pfad des privaten Client-Keys; bei server_only() leer.
    [[nodiscard]] const std::string& key_file() const noexcept { return key_file_; }
    // true, wenn ein Client-Zertifikat gesetzt ist (mTLS statt nur
    // Serververifikation).
    [[nodiscard]] bool uses_mutual_tls() const noexcept
    {
        return !certificate_file_.empty();
    }
    // Gewaehlte Identitaetspruefung der Gegenstelle (Name oder nur Kette).
    [[nodiscard]] EndpointIdentityPolicy identity_policy() const noexcept
    {
        return policy_;
    }
    // Aktuelle Entwicklungsschalter (Default: alles aus).
    [[nodiscard]] const UnsafeTlsOptions& unsafe() const noexcept { return unsafe_; }

    // Entwicklungsschalter setzen (verkettbar). Mit
    // disable_peer_verification verlangt validate() keine CA-Datei mehr.
    TlsCredentials& set_unsafe_options(UnsafeTlsOptions options)
    {
        unsafe_ = options;
        return *this;
    }

    // Prueft Vollstaendigkeit und Lesbarkeit der Dateien VOR dem ersten
    // Verbindungsversuch.
    // Fehler: MissingCredentials (Pfad leer) oder FileNotReadable. Der
    // Inhalt der Dateien wird hier nicht geprueft.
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
    // Leerer Schluessel (empty() == true).
    HmacKey() = default;
    // Uebernimmt die Bytes ungeprueft; die Laenge von 32 Byte stellen
    // HmacCredentials::from_hex()/from_file() sicher.
    explicit HmacKey(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}
    // Ueberschreibt den Schluesselspeicher (OPENSSL_cleanse).
    ~HmacKey();

    // Kopien und Verschiebungen sind erlaubt; jede Kopie haelt (und loescht)
    // ihren eigenen Puffer.
    HmacKey(const HmacKey&) = default;
    HmacKey& operator=(const HmacKey&) = default;
    HmacKey(HmacKey&&) = default;
    HmacKey& operator=(HmacKey&&) = default;

    // Rohes Schluesselmaterial — nie loggen oder in Meldungen zitieren.
    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept
    {
        return bytes_;
    }
    // true, solange kein Schluesselmaterial gesetzt ist.
    [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }

private:
    std::vector<std::uint8_t> bytes_;
};

// Ein HMAC-Schluessel samt Key-ID (kid), wie ihn set_hmac() erwartet. Nur
// ueber die Fabriken erzeugbar, die Format und Laenge pruefen.
class HmacCredentials {
public:
    // 64 Hex-Zeichen aus einer Datei (Mode 0600, nie im Repo).
    // Fehler: FileNotReadable, sonst wie from_hex() (Meldung nennt den Pfad,
    // nie den Inhalt).
    static Result<HmacCredentials> from_file(std::string kid, const std::string& path);
    // Dekodiert genau 64 Hex-Zeichen (Whitespace wird uebersprungen) zu 32
    // Bytes. Leere kid, Nicht-Hex-Zeichen oder falsche Laenge ->
    // Configuration/MissingCredentials.
    static Result<HmacCredentials> from_hex(std::string kid, std::string_view hex);

    // Key-ID, unter der das Geraet diesen Schluessel kennt.
    [[nodiscard]] const std::string& kid() const noexcept { return kid_; }
    // Der gepruefte 32-Byte-Schluessel.
    [[nodiscard]] const HmacKey& key() const noexcept { return key_; }

private:
    // Nur fuer die Fabriken: uebernimmt bereits geprueftes Material.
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

// Genau ein fest konfigurierter Schluessel fuer eine kid (lokaler Client).
class FixedCredentialProvider final : public CredentialProvider {
public:
    // expected_device_id leer = jede Identitaet akzeptieren (das Geraet ist
    // ohnehin per mTLS authentisiert).
    FixedCredentialProvider(std::string kid, HmacKey key,
                            std::string expected_device_id = {});

    // Liefert den Schluessel, wenn kid uebereinstimmt. Fehler (Domain
    // Authentication): AuthRejected bei abweichender device_id, UnknownKeyId
    // bei anderer kid.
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
    // Fuer alle drei Setter gilt: gesperrt (verbunden) -> InvalidState.

    // Setzt die TLS-Zugangsdaten; die Dateien werden sofort geprueft, bei
    // einem Fehler bleibt die bisherige Einstellung bestehen.
    Status set_tls(TlsCredentials credentials);
    // Setzt KID und Schluessel; legt dafuer einen FixedCredentialProvider an
    // und ersetzt einen zuvor gesetzten Provider.
    Status set_hmac(HmacCredentials credentials);
    // Setzt einen eigenen Provider (Backend: Schluessel aus DB/Vault).
    // nullptr -> MissingCredentials.
    Status set_credential_provider(std::shared_ptr<CredentialProvider> provider);

    // Erwartete Geraeteidentitaet; leer = keine Pruefung. Nicht durch die
    // Sperre geschuetzt; wirkt ab der naechsten Session.
    void set_expected_device_id(std::string device_id);

    // nullptr, solange set_tls() nicht erfolgreich war.
    [[nodiscard]] const TlsCredentials* tls() const noexcept
    {
        return has_tls_ ? &tls_ : nullptr;
    }
    // Aktueller Provider (aus set_hmac() oder set_credential_provider());
    // nullptr, wenn keiner gesetzt ist.
    [[nodiscard]] const std::shared_ptr<CredentialProvider>& credentials() const noexcept
    {
        return provider_;
    }
    // kid des letzten set_hmac(); leer, wenn nur ein eigener Provider
    // gesetzt wurde.
    [[nodiscard]] const std::string& kid() const noexcept { return kid_; }
    // Zuletzt gesetzte erwartete device_id; leer = keine Pruefung.
    [[nodiscard]] const std::string& expected_device_id() const noexcept
    {
        return expected_device_id_;
    }

    // Nach connect() duerfen Sicherheitsparameter nicht mehr still wechseln
    // (Konzept §8.3) — der Client sperrt sie mit lock().
    void lock() noexcept { locked_ = true; }
    // Hebt die Sperre auf (Client: nach Verbindungsende/-fehlschlag).
    void unlock() noexcept { locked_ = false; }
    // true, solange die Setter gesperrt sind.
    [[nodiscard]] bool locked() const noexcept { return locked_; }

    // require_tls = false nur fuer Clients mit eigener Transport-Factory
    // (Tests/Backend) — der lokale Geraeteserver verlangt immer mTLS.
    // Fehler: MissingCredentials ohne TLS (falls verlangt) oder ohne
    // Credential-Provider; gesetzte TLS-Dateien werden erneut geprueft.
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
