// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung der Sicherheitskonfiguration (TLS-Dateien, HMAC-Keys,
// Credential-Provider).
#include "fountainer/security.hpp"

#include <cctype>
#include <fstream>
#include <sstream>
#include <utility>

#include <openssl/crypto.h>

namespace fountainer {
namespace {

// Prueft, dass path gesetzt ist und sich zum Lesen oeffnen laesst (der
// Inhalt wird nicht gelesen). what benennt die Einstellung in der
// Fehlermeldung. Leer -> MissingCredentials, nicht oeffenbar ->
// FileNotReadable.
Status require_readable(const std::string& path, const char* what)
{
    if (path.empty()) {
        return fail(config_error(ErrorCode::MissingCredentials,
                                 std::string(what) + " is not configured"));
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail(config_error(ErrorCode::FileNotReadable,
                                 std::string(what) + " is not readable: " + path));
    }
    return ok();
}

// Wandelt 64 Hex-Zeichen (Gross-/Kleinschreibung egal) in 32 Bytes.
// Whitespace wird ueberall uebersprungen, damit ein Zeilenende in der
// Schluesseldatei nicht stoert. Jedes andere Zeichen, eine ungerade
// Zeichenzahl oder eine andere Laenge als 32 Bytes -> MissingCredentials.
Result<std::vector<std::uint8_t>> decode_hex_key(std::string_view hex)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(32);
    // high haelt das obere Halbbyte, bis das untere kommt (-1 = keins offen).
    int high = -1;
    for (const char c : hex) {
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        int nibble;
        if (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
        else {
            // NIE den Dateiinhalt zitieren — es ist Schluesselmaterial.
            return fail(config_error(ErrorCode::MissingCredentials,
                                     "hmac key contains a non-hex character"));
        }
        if (high < 0) {
            high = nibble;
        } else {
            bytes.push_back(static_cast<std::uint8_t>((high << 4) | nibble));
            high = -1;
        }
    }
    // Offenes Halbbyte (ungerade Zeichenzahl) oder falsche Laenge.
    if (high >= 0 || bytes.size() != 32) {
        return fail(config_error(
            ErrorCode::MissingCredentials,
            "hmac key must be exactly 64 hex characters (32 bytes), got " +
                std::to_string(bytes.size()) + " bytes"));
    }
    return bytes;
}

}  // namespace

// --- TlsCredentials ---------------------------------------------------------

// Fuellt nur die Pfade; geprueft wird erst in validate(). Ein gesetztes
// Client-Zertifikat ist das Merkmal fuer mTLS (uses_mutual_tls()).
TlsCredentials TlsCredentials::mutual_tls(std::string ca_file,
                                          std::string client_certificate_file,
                                          std::string client_key_file,
                                          EndpointIdentityPolicy policy)
{
    TlsCredentials out;
    out.ca_file_ = std::move(ca_file);
    out.certificate_file_ = std::move(client_certificate_file);
    out.key_file_ = std::move(client_key_file);
    out.policy_ = policy;
    return out;
}

// Wie mutual_tls(), aber Zertifikat und Key bleiben leer — damit liefert
// uses_mutual_tls() false und es wird kein Client-Zertifikat geladen.
TlsCredentials TlsCredentials::server_only(std::string ca_file,
                                           EndpointIdentityPolicy policy)
{
    TlsCredentials out;
    out.ca_file_ = std::move(ca_file);
    out.policy_ = policy;
    return out;
}

// Die CA-Datei ist nur noetig, solange die Peer-Verifikation aktiv ist;
// Zertifikat und Key nur bei mTLS. Geprueft wird die Lesbarkeit, nicht der
// Inhalt — den prueft make_ssl_context() beim Laden. Der erste Fehler wird
// zurueckgegeben.
Status TlsCredentials::validate() const
{
    if (!unsafe_.disable_peer_verification) {
        if (auto status = require_readable(ca_file_, "tls ca_file"); !status) {
            return status;
        }
    }
    if (uses_mutual_tls()) {
        if (auto status = require_readable(certificate_file_,
                                           "tls client_certificate_file");
            !status) {
            return status;
        }
        if (auto status = require_readable(key_file_, "tls client_key_file");
            !status) {
            return status;
        }
    }
    return ok();
}

// --- HmacKey / HmacCredentials ---------------------------------------------

// Ueberschreibt die Schluesselbytes vor der Freigabe. OPENSSL_cleanse statt
// memset, weil der Compiler ein memset auf sterbenden Speicher entfernen
// darf. Jede Kopie des Schluessels loescht nur ihren eigenen Puffer.
HmacKey::~HmacKey()
{
    if (!bytes_.empty()) {
        OPENSSL_cleanse(bytes_.data(), bytes_.size());
    }
}

// Liest die ganze Datei und delegiert an from_hex(). Im Fehlerfall wird
// nur der PFAD an die Meldung gehaengt, nie der Dateiinhalt.
Result<HmacCredentials> HmacCredentials::from_file(std::string kid,
                                                   const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail(config_error(ErrorCode::FileNotReadable,
                                 "hmac key file is not readable: " + path));
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    auto result = from_hex(std::move(kid), buffer.str());
    if (!result) {
        Error error = result.error();
        error.message += " (" + path + ")";
        return fail(std::move(error));
    }
    return result;
}

// Einziger Weg zu gueltigen HmacCredentials (der Konstruktor ist privat):
// die KID darf nicht leer sein, der Schluessel muss exakt 32 Bytes ergeben.
Result<HmacCredentials> HmacCredentials::from_hex(std::string kid,
                                                  std::string_view hex)
{
    if (kid.empty()) {
        return fail(config_error(ErrorCode::MissingCredentials,
                                 "hmac kid must not be empty"));
    }
    auto bytes = decode_hex_key(hex);
    if (!bytes) return fail(bytes.error());
    return HmacCredentials(std::move(kid), HmacKey(std::move(*bytes)));
}

// --- FixedCredentialProvider ------------------------------------------------

// Speichert genau ein Tripel (KID, Schluessel, optionale Geraetebindung);
// keine Pruefung an dieser Stelle.
FixedCredentialProvider::FixedCredentialProvider(std::string kid, HmacKey key,
                                                 std::string expected_device_id)
    : kid_(std::move(kid)),
      key_(std::move(key)),
      expected_device_id_(std::move(expected_device_id))
{
}

// Gibt eine Kopie des Schluessels heraus, wenn die vom Geraet genannte KID
// der konfigurierten entspricht (sonst UnknownKeyId). Die device_id wird
// nur geprueft, wenn eine Geraetebindung gesetzt ist (sonst AuthRejected).
// Beide Fehler liegen in der Domain Authentication.
Result<HmacKey> FixedCredentialProvider::resolve(std::string_view device_id,
                                                 std::string_view kid)
{
    if (!expected_device_id_.empty() && device_id != expected_device_id_) {
        return fail(make_error(ErrorDomain::Authentication, ErrorCode::AuthRejected,
                               "unexpected device_id '" + std::string(device_id) +
                                   "' (configured: " + expected_device_id_ + ")"));
    }
    if (kid != kid_) {
        return fail(make_error(ErrorDomain::Authentication, ErrorCode::UnknownKeyId,
                               "device offers kid '" + std::string(kid) +
                                   "', configured is '" + kid_ + "'"));
    }
    return key_;
}

// --- SecurityConfiguration --------------------------------------------------

// Uebernimmt die TLS-Daten nur, wenn sie validate() bestehen; bei einem
// Fehler bleibt die bisherige Konfiguration unveraendert. locked_ ist ein
// einfaches bool ohne Sperre — der Client setzt es auf seinem IO-Thread.
Status SecurityConfiguration::set_tls(TlsCredentials credentials)
{
    if (locked_) {
        return fail(make_error(ErrorDomain::Configuration, ErrorCode::InvalidState,
                               "TLS cannot be changed while connected"));
    }
    if (auto status = credentials.validate(); !status) return status;
    tls_ = std::move(credentials);
    has_tls_ = true;
    return ok();
}

// Merkt die KID (nur zur Auskunft ueber kid(); im Handshake entscheidet
// der Provider anhand der vom Geraet angebotenen KIDs) und ersetzt
// den Provider durch einen FixedCredentialProvider mit einer Kopie des
// Schluessels. Ein zuvor gesetzter eigener Provider geht dabei verloren.
Status SecurityConfiguration::set_hmac(HmacCredentials credentials)
{
    if (locked_) {
        return fail(make_error(ErrorDomain::Configuration, ErrorCode::InvalidState,
                               "HMAC credentials cannot be changed while connected"));
    }
    kid_ = credentials.kid();
    // Bewusst OHNE Geraetebindung: die Identitaetspruefung macht immer die
    // Session mit dem AKTUELLEN expected_device_id() — sonst haengt das
    // Verhalten von der Reihenfolge set_hmac()/set_expected_device_id() ab.
    provider_ = std::make_shared<FixedCredentialProvider>(credentials.kid(),
                                                          credentials.key());
    return ok();
}

// Ersetzt den Provider (auch den aus set_hmac()). kid_ wird hier nicht
// angefasst: sie behaelt den Wert eines frueheren set_hmac() bzw. bleibt
// leer.
Status SecurityConfiguration::set_credential_provider(
    std::shared_ptr<CredentialProvider> provider)
{
    if (locked_) {
        return fail(make_error(ErrorDomain::Configuration, ErrorCode::InvalidState,
                               "credential provider cannot be changed while connected"));
    }
    if (!provider) {
        return fail(config_error(ErrorCode::MissingCredentials,
                                 "credential provider must not be null"));
    }
    provider_ = std::move(provider);
    return ok();
}

// Anders als die uebrigen Setter nicht durch locked_ geschuetzt; der Wert
// wird beim Anlegen der naechsten Session gelesen.
void SecurityConfiguration::set_expected_device_id(std::string device_id)
{
    expected_device_id_ = std::move(device_id);
}

// Gesamtpruefung vor build()/connect(): TLS muss vorhanden sein (ausser
// require_tls = false), vorhandene TLS-Dateien werden ERNEUT auf Lesbarkeit
// geprueft (sie koennen seit set_tls() verschwunden sein), und es muss ein
// Credential-Provider gesetzt sein.
Status SecurityConfiguration::validate(bool require_tls) const
{
    if (!has_tls_ && require_tls) {
        return fail(config_error(ErrorCode::MissingCredentials,
                                 "no TLS credentials configured — the local "
                                 "device server requires mutual TLS"));
    }
    if (has_tls_) {
        if (auto status = tls_.validate(); !status) return status;
    }
    if (!provider_) {
        return fail(config_error(ErrorCode::MissingCredentials,
                                 "no HMAC credentials configured — the Fountain "
                                 "handshake cannot complete"));
    }
    return ok();
}

}  // namespace fountainer
