// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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

namespace fountainer {

struct DeviceConfig {
    std::string host;                 // IP ("192.168.1.101") ODER Domain
    std::uint16_t port = 4443;        // lokaler firmware_server (Plan: 4443)
    std::string path = "/ws";
    std::string subprotocol = "fountain";
};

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

struct ConnectionConfig {
    bool auto_reconnect = true;
    std::chrono::seconds connect_timeout{10};
    std::chrono::seconds reconnect_initial{1};
    std::chrono::seconds reconnect_max{30};
    // WS-Keepalive (Ping nach der Haelfte, Close nach Ablauf ohne Traffic;
    // 0 = aus). Erkennt hart resettete/stromlose Geraete (Half-Open-TCP).
    std::chrono::seconds idle_timeout{60};
};

struct LoggingConfig {
    std::string level = "info";       // trace|debug|info|warn|error
};

// Ein Schritt einer Test-/Kommandosequenz (nach RUNNING abgefeuert). Deckt die
// volle Web-UI-Oberflaeche ab: dp_read, dp_write, command, log_read, ...
struct FountainStep {
    std::string type;                 // Nachrichtentyp (muss in der META stehen)
    nlohmann::json body;              // beliebiger Request-Body
    std::chrono::milliseconds delay{0};   // Pause VOR diesem Schritt
    std::chrono::seconds timeout{10};     // Antwort-Timeout (Request-Typen)
};

// Fountain-v2.2-Protokollschicht (Server-Rolle). Sektion "fountain" in der
// JSON-Config; fehlt sie, laeuft der Debug-Handler (reine Transportstufe).
struct FountainConfig {
    bool enabled = false;             // true, wenn die Sektion vorhanden ist
    std::string device_id;            // erwartete Identitaet ("fnt-000001")
    std::string serial;               // nur Logging/Abgleich ("00464E54...")
    std::string kid = "1";
    std::string hmac_key_file;        // PFAD zur Key-Datei — NIE der Schluessel
    std::chrono::seconds handshake_timeout{15};
    bool dp_read_on_ready = true;     // Voll-Snapshot-Smoke nach RUNNING
    std::vector<FountainStep> sequence;   // leer = nur der dp_read-Smoke
    bool loop = false;                    // Sequenz nach Ende neu starten
};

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

}  // namespace fountainer
