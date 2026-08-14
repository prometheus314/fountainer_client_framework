// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Konfiguration des fountainer_client (Konzept §9-§11): JSON-Datei, beim
// Start vollstaendig validiert — Fehler sollen VOR dem ersten
// Verbindungsversuch auffallen.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>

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
};

struct LoggingConfig {
    std::string level = "info";       // trace|debug|info|warn|error
};

struct Config {
    DeviceConfig device;
    TlsConfig tls;
    ConnectionConfig connection;
    LoggingConfig logging;
};

// Laedt und VALIDIERT die Konfiguration; wirft std::runtime_error mit einer
// verstaendlichen Meldung bei jedem Verstoss (Konzept §11).
Config load_config(const std::string& path);

}  // namespace fountainer
