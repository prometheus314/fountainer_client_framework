// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Laden und Validieren der JSON-Konfiguration (load_config).
#include "fountainer/config.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "fountainer/protocol/fountain_messages.hpp"

namespace fountainer {

namespace {

// Wirft std::runtime_error, wenn der Pfad leer ist oder nicht existiert.
// Nur Existenz, keine Lese- oder Inhaltspruefung; what ist der
// Konfigurationsschluessel fuer die Meldung.
void require_file(const std::string& path, const std::string& what)
{
    if (path.empty()) {
        throw std::runtime_error(what + " not configured");
    }
    if (!std::filesystem::exists(path)) {
        throw std::runtime_error(what + " does not exist: " + path);
    }
}

// Liest eine ganzzahlige Sekundenangabe; fehlt der Schluessel, gilt
// fallback (der Default aus der Config-Struktur). Ein Wert vom falschen
// JSON-Typ loest eine json::exception aus, die load_config() umsetzt.
std::chrono::seconds read_seconds(const nlohmann::json& json,
                                  const std::string& key,
                                  std::chrono::seconds fallback)
{
    return std::chrono::seconds(
        json.value(key, static_cast<std::int64_t>(fallback.count())));
}

// --- Validierung je Abschnitt -----------------------------------------------
// Alle validate_*-Funktionen werfen beim ersten Verstoss std::runtime_error
// mit dem betroffenen Konfigurationsschluessel.

// Endpunkt: Host gesetzt, Port ungleich 0, absoluter WebSocket-Pfad.
void validate_device(const DeviceConfig& device)
{
    if (device.host.empty()) {
        throw std::runtime_error("device.host is missing");
    }
    if (device.port == 0) {
        throw std::runtime_error("device.port must not be 0");
    }
    if (device.path.empty() || device.path.front() != '/') {
        throw std::runtime_error(
            "device.path must be a non-empty absolute path: '" + device.path +
            "'");
    }
}

// TLS: Dateien nur verlangen, wenn die jeweilige Funktion aktiv ist;
// verify_hostname muss einer der drei bekannten Modi sein.
void validate_tls(const TlsConfig& tls)
{
    if (tls.verify_peer) {
        require_file(tls.ca_file, "tls.ca_file");
    }
    if (tls.use_mtls) {
        require_file(tls.client_cert_file, "tls.client_cert_file");
        require_file(tls.client_key_file, "tls.client_key_file");
    }
    if (tls.verify_hostname != "auto" && tls.verify_hostname != "on" &&
        tls.verify_hostname != "off") {
        throw std::runtime_error(
            "tls.verify_hostname must be \"auto\", \"on\" or \"off\": '" +
            tls.verify_hostname + "'");
    }
}

// Zeitwerte: Timeouts positiv, Backoff-Obergrenze nicht unter dem
// Startwert, Idle-Timeout darf 0 (aus) sein.
void validate_connection(const ConnectionConfig& connection)
{
    if (connection.connect_timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("connection.connect_timeout_s must be > 0");
    }
    if (connection.reconnect_initial <= std::chrono::seconds::zero()) {
        throw std::runtime_error("connection.reconnect_initial_s must be > 0");
    }
    if (connection.reconnect_max < connection.reconnect_initial) {
        throw std::runtime_error(
            "connection.reconnect_max_s must be >= reconnect_initial_s");
    }
    if (connection.idle_timeout < std::chrono::seconds::zero()) {
        throw std::runtime_error(
            "connection.idle_timeout_s must be >= 0 (0 disables keepalive)");
    }
}

// Log-Level hier hart pruefen — log::set_level() wuerde einen unbekannten
// Namen stillschweigend ignorieren.
void validate_logging(const LoggingConfig& logging)
{
    const auto& level = logging.level;
    if (level != "trace" && level != "debug" && level != "info" &&
        level != "warn" && level != "error") {
        throw std::runtime_error(
            "logging.level must be trace|debug|info|warn|error: '" + level +
            "'");
    }
}

// Ein Sequenzschritt: bekannter Nachrichtentyp, Pause nicht negativ,
// Antwort-Timeout positiv.
void validate_step(const FountainStep& step)
{
    if (protocol::find_meta(step.type) == nullptr) {
        throw std::runtime_error(
            "fountain.sequence: unknown message type '" + step.type + "'");
    }
    if (step.delay < std::chrono::milliseconds::zero()) {
        throw std::runtime_error(
            "fountain.sequence: delay_ms must be >= 0 (" + step.type + ")");
    }
    if (step.timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error(
            "fountain.sequence: timeout_s must be > 0 (" + step.type + ")");
    }
}

// Fountain-Abschnitt: Identitaet, Schluesseldatei, Handshake-Timeout und
// jeder Schritt der Sequenz. Ohne den Abschnitt (enabled = false) wird
// nichts geprueft.
void validate_fountain(const FountainConfig& fountain)
{
    if (!fountain.enabled) return;

    if (fountain.device_id.empty()) {
        throw std::runtime_error("fountain.device_id is missing");
    }
    if (fountain.kid.empty()) {
        throw std::runtime_error("fountain.kid is missing");
    }
    // Nur Existenz/Pfad hier; den INHALT prueft
    // HmacCredentials::from_file() vor dem ersten Connect.
    require_file(fountain.hmac_key_file, "fountain.hmac_key_file");
    if (fountain.handshake_timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("fountain.handshake_timeout_s must be > 0");
    }
    for (const auto& step : fountain.sequence) {
        validate_step(step);
    }
}

// Prueft die fertig gefuellte Config auf Plausibilitaet. Reihenfolge (und
// damit der zuerst gemeldete Verstoss): device, tls, connection, logging,
// fountain.
void validate(const Config& config)
{
    validate_device(config.device);
    validate_tls(config.tls);
    validate_connection(config.connection);
    validate_logging(config.logging);
    validate_fountain(config.fountain);
}

// --- Parsen je Abschnitt ----------------------------------------------------
// Alle parse_*-Funktionen fuellen ihren Abschnitt aus dem JSON-Objekt;
// fehlende Schluessel bekommen den Default. Ein Wert vom falschen JSON-Typ
// loest eine json::exception aus, die load_config() umsetzt.

// Abschnitt "device". Der Port wird erst als int gelesen und auf den
// Bereich geprueft, damit der Cast auf uint16_t nichts abschneidet.
void parse_device(const nlohmann::json& json, DeviceConfig& device)
{
    device.host = json.value("host", "");

    const int port = json.value("port", 4443);
    if (port < 0 || port > 65535) {
        throw std::runtime_error("device.port out of range: " +
                                 std::to_string(port));
    }
    device.port = static_cast<std::uint16_t>(port);

    device.path = json.value("path", "/ws");
    device.subprotocol = json.value("websocket_subprotocol", "fountain");
}

// Abschnitt "tls". verify_hostname darf abwaertskompatibel auch ein
// JSON-Bool sein, das auf "on"/"off" abgebildet wird.
void parse_tls(const nlohmann::json& json, TlsConfig& tls)
{
    tls.ca_file = json.value("ca_file", "");
    tls.client_cert_file = json.value("client_cert_file", "");
    tls.client_key_file = json.value("client_key_file", "");
    tls.verify_peer = json.value("verify_peer", true);
    tls.use_mtls = json.value("use_mtls", true);

    if (json.contains("verify_hostname")) {
        const auto& raw = json.at("verify_hostname");
        if (raw.is_boolean()) {
            tls.verify_hostname = raw.get<bool>() ? "on" : "off";
        } else {
            tls.verify_hostname = raw.get<std::string>();
        }
    }
}

// Abschnitt "connection": Reconnect-Schalter und Zeitwerte in Sekunden.
void parse_connection(const nlohmann::json& json, ConnectionConfig& connection)
{
    connection.auto_reconnect = json.value("auto_reconnect", true);
    connection.connect_timeout =
        read_seconds(json, "connect_timeout_s", connection.connect_timeout);
    connection.reconnect_initial =
        read_seconds(json, "reconnect_initial_s", connection.reconnect_initial);
    connection.reconnect_max =
        read_seconds(json, "reconnect_max_s", connection.reconnect_max);
    connection.idle_timeout =
        read_seconds(json, "idle_timeout_s", connection.idle_timeout);
}

// Ein Eintrag von "fountain.sequence"; der Typ wird erst in validate_step()
// geprueft.
FountainStep parse_step(const nlohmann::json& json)
{
    FountainStep step;
    step.type = json.value("type", "");
    step.body = json.value("body", nlohmann::json::object());
    step.delay = std::chrono::milliseconds(json.value("delay_ms", 0));
    step.timeout = std::chrono::seconds(json.value("timeout_s", 10));
    return step;
}

// Abschnitt "fountain". Allein sein Vorhandensein schaltet Fountain ein
// (enabled = true); die Nachrichtenfolge "sequence" ist optional.
void parse_fountain(const nlohmann::json& json, FountainConfig& fountain)
{
    fountain.enabled = true;
    fountain.device_id = json.value("device_id", "");
    fountain.serial = json.value("serial", "");
    fountain.kid = json.value("kid", "1");
    fountain.hmac_key_file = json.value("hmac_key_file", "");
    fountain.handshake_timeout =
        read_seconds(json, "handshake_timeout_s", fountain.handshake_timeout);
    fountain.loop = json.value("loop", false);

    if (json.contains("sequence")) {
        for (const auto& entry : json.at("sequence")) {
            fountain.sequence.push_back(parse_step(entry));
        }
    }
}

// Verteilt das Wurzelobjekt auf die Abschnitte. Jeder Abschnitt ist
// optional; fehlt er, bleiben die Defaults der Config-Struktur stehen
// (validate() bemaengelt dann z. B. den fehlenden Host).
Config parse_config(const nlohmann::json& json)
{
    Config config;
    if (json.contains("device")) parse_device(json.at("device"), config.device);
    if (json.contains("tls")) parse_tls(json.at("tls"), config.tls);
    if (json.contains("connection")) {
        parse_connection(json.at("connection"), config.connection);
    }
    if (json.contains("logging")) {
        config.logging.level = json.at("logging").value("level", "info");
    }
    if (json.contains("fountain")) {
        parse_fountain(json.at("fountain"), config.fountain);
    }
    return config;
}

}  // namespace

// JSON lesen (Kommentare erlaubt), Abschnitte parsen, dann validate();
// JSON-Fehler werden in std::runtime_error mit Dateinamen umgesetzt.
Config load_config(const std::string& path)
{
    std::ifstream stream(path);
    if (!stream) {
        throw std::runtime_error("cannot open config file: " + path);
    }

    Config config;
    try {
        config = parse_config(nlohmann::json::parse(stream,
                                                    /*callback=*/nullptr,
                                                    /*allow_exceptions=*/true,
                                                    /*ignore_comments=*/true));
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error("invalid JSON in " + path + ": " + e.what());
    }

    // Ausserhalb des try: Validierungsfehler sind bereits runtime_error und
    // sollen nicht als "invalid JSON" umetikettiert werden.
    validate(config);
    return config;
}

namespace {

// Heuristik fuer verify_hostname=auto: nur Ziffern und Punkte (IPv4) oder
// ein Doppelpunkt (IPv6) gelten als IP-Adresse statt DNS-Name.
bool is_ip_literal(const std::string& host)
{
    return host.find_first_not_of("0123456789.") == std::string::npos ||
           host.find(':') != std::string::npos;
}

// Uebersetzt tls.verify_hostname in die Identitaetspolicy: "off" und "auto"
// bei einer IP-Adresse pruefen nur die Kette gegen die private CA
// (DHCP-Geraete-IP ohne IP-SAN), sonst wird der DNS-Name mitgeprueft.
EndpointIdentityPolicy identity_policy(const Config& config)
{
    const auto& mode = config.tls.verify_hostname;
    if (mode == "off" || (mode == "auto" && is_ip_literal(config.device.host))) {
        return EndpointIdentityPolicy::VerifyCertificateChainOnly;
    }
    return EndpointIdentityPolicy::VerifyDnsName;
}

}  // namespace

Result<Client> make_client(const Config& config)
{
    const auto policy = identity_policy(config);
    auto tls = config.tls.use_mtls
                   ? TlsCredentials::mutual_tls(config.tls.ca_file,
                                                config.tls.client_cert_file,
                                                config.tls.client_key_file, policy)
                   : TlsCredentials::server_only(config.tls.ca_file, policy);
    // verify_peer=false schaltet die Zertifikatspruefung der Gegenstelle
    // ganz ab — nur ueber die ausdruecklich "unsafe" benannte Option.
    if (!config.tls.verify_peer) {
        tls.set_unsafe_options(UnsafeTlsOptions{.disable_peer_verification = true});
    }

    auto hmac = HmacCredentials::from_file(config.fountain.kid,
                                           config.fountain.hmac_key_file);
    if (!hmac) return fail(hmac.error());

    ClientOptions options;
    options.connect_timeout = config.connection.connect_timeout;
    options.transport_idle_timeout = config.connection.idle_timeout;
    options.handshake_timeout = config.fountain.handshake_timeout;
    options.reconnect.enabled = config.connection.auto_reconnect;
    options.reconnect.initial_delay = config.connection.reconnect_initial;
    options.reconnect.max_delay = config.connection.reconnect_max;

    return Client::builder(Endpoint{config.device.host, config.device.port,
                                    config.device.path, config.device.subprotocol})
        .with_tls(std::move(tls))
        .with_hmac(std::move(*hmac))
        .with_expected_device(config.fountain.device_id)
        .with_options(std::move(options))
        .build();
}

}  // namespace fountainer
