// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Konfiguration des fountainer_client (Konzept §9-§11): JSON-Datei, beim
// Start vollstaendig validiert — Fehler sollen VOR dem ersten
// Verbindungsversuch auffallen.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/client.hpp>

namespace fountainer {

// Sektion "device": Adresse des Geraets (path muss mit '/' beginnen, port
// darf nicht 0 sein). subprotocol steht im JSON als "websocket_subprotocol".
struct DeviceConfig {
    std::string host;                 // IP ("192.0.2.10") ODER Domain
    std::uint16_t port = 4443;        // lokaler firmware_server (Plan: 4443)
    std::string path = "/ws";
    std::string subprotocol = "fountain";
};

// Sektion "tls": Pfade zu CA, Client-Zertifikat und -Key (PEM). ca_file muss
// existieren, wenn verify_peer gesetzt ist; Zertifikat und Key, wenn
// use_mtls gesetzt ist.
struct TlsConfig {
    std::string ca_file;
    std::string client_cert_file;
    std::string client_key_file;
    bool verify_peer = true;
    bool use_mtls = true;
    // "auto": Hostname-Verifikation nur bei Domain-Endpunkten — bei einer
    // IP wird CA-gepinnt ohne Hostname-Check verbunden (DHCP-Geraete-IP,
    // dokumentierte Strategie im Umsetzungsplan Firmware-Server).
    // "on"/"off" erzwingen das Verhalten unabhaengig vom Endpunkt-Typ.
    std::string verify_hostname = "auto";
};

// Sektion "connection": Timeouts und Reconnect-Backoff. JSON-Keys tragen
// das Suffix _s (connect_timeout_s, reconnect_initial_s, reconnect_max_s,
// idle_timeout_s); Werte in Sekunden.
struct ConnectionConfig {
    bool auto_reconnect = true;
    std::chrono::seconds connect_timeout{10};
    std::chrono::seconds reconnect_initial{1};
    std::chrono::seconds reconnect_max{30};
    // WS-Keepalive (Ping nach der Haelfte, Close nach Ablauf ohne Traffic;
    // 0 = aus). Erkennt hart resettete/stromlose Geraete (Half-Open-TCP).
    std::chrono::seconds idle_timeout{60};
};

// Sektion "logging": Level-Filter des Kategorie-Loggers.
struct LoggingConfig {
    std::string level = "info";       // trace|debug|info|warn|error
};

// Ein Schritt einer Test-/Kommandosequenz (`fountainer-cli ... script`):
// beliebige Nachrichten wie dp_read, dp_write, command, log_read, ...
struct FountainStep {
    std::string type;                 // Nachrichtentyp (muss in der META stehen)
    nlohmann::json body;              // beliebiger Request-Body
    std::chrono::milliseconds delay{0};   // Pause VOR diesem Schritt
    std::chrono::seconds timeout{10};     // Antwort-Timeout (Request-Typen)
};

// Fountain-v2.2-Protokollschicht (Controller-Rolle). Sektion "fountain" in
// der JSON-Config; ohne sie fehlt der HMAC-Schluessel und es kommt keine
// Session zustande.
struct FountainConfig {
    bool enabled = false;             // true, wenn die Sektion vorhanden ist
    std::string device_id;            // erwartete Identitaet ("esp32-XXXXXXXXXXXX")
    std::string serial;               // nur Logging/Abgleich (16 Hex-Zeichen)
    std::string kid = "1";
    std::string hmac_key_file;        // PFAD zur Key-Datei — NIE der Schluessel
    std::chrono::seconds handshake_timeout{15};
    std::vector<FountainStep> sequence;   // fuer `fountainer-cli ... script`
    bool loop = false;                    // Sequenz nach Ende neu starten
};

// Gesamte Konfigurationsdatei; fehlende Sektionen behalten ihre Defaults
// (und scheitern ggf. in der Validierung, z. B. device.host).
struct Config {
    DeviceConfig device;
    TlsConfig tls;
    ConnectionConfig connection;
    LoggingConfig logging;
    FountainConfig fountain;
};

// Laedt und VALIDIERT die Konfiguration; wirft std::runtime_error mit einer
// verstaendlichen Meldung bei jedem Verstoss (Konzept §11).
Config load_config(const std::string& path);

// Baut aus einer geladenen Konfiguration einen fertig eingerichteten Client
// (noch nicht verbunden): Endpunkt, TLS (mit oder ohne Client-Zertifikat,
// je nach tls.use_mtls), erwartete device_id, HMAC-Schluessel aus der
// Schluesseldatei, Timeouts und Reconnect-Verhalten.
[[nodiscard]] Result<Client> make_client(const Config& config);

}  // namespace fountainer
