// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Configuration of the fountainer_client (concept §9-§11): JSON file, fully
// validated at startup.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/client.hpp>

namespace fountainer {

// path must start with '/', port must not be 0. subprotocol appears in the
// JSON as "websocket_subprotocol".
struct DeviceConfig {
    std::string host;                 // IP ("192.0.2.10") OR domain
    std::uint16_t port = 4443;        // local firmware_server (plan: 4443)
    std::string path = "/ws";
    std::string subprotocol = "fountain";
};

// ca_file must exist if verify_peer is set; certificate and key if use_mtls
// is set.
struct TlsConfig {
    std::string ca_file;
    std::string client_cert_file;
    std::string client_key_file;
    bool verify_peer = true;
    bool use_mtls = true;
    // "auto": hostname check only for domain endpoints; for an IP (DHCP) the
    // connection is CA-pinned without a hostname check. "on"/"off" force it.
    std::string verify_hostname = "auto";
};

// JSON keys carry the suffix _s (connect_timeout_s, ...); values in seconds.
struct ConnectionConfig {
    bool auto_reconnect = true;
    std::chrono::seconds connect_timeout{10};
    std::chrono::seconds reconnect_initial{1};
    std::chrono::seconds reconnect_max{30};
    // WS keepalive (0 = off); detects hard-reset devices (half-open TCP).
    std::chrono::seconds idle_timeout{60};
};

struct LoggingConfig {
    std::string level = "info";       // trace|debug|info|warn|error
};

// One step of a sequence for `fountainer-cli ... script`.
struct FountainStep {
    std::string type;                 // message type (must be in the META)
    nlohmann::json body;              // arbitrary request body
    std::chrono::milliseconds delay{0};   // pause BEFORE this step
    std::chrono::seconds timeout{10};     // response timeout (request types)
};

// Section "fountain"; without it the HMAC key is missing and no session is
// established.
struct FountainConfig {
    bool enabled = false;             // true if the section is present
    std::string device_id;            // expected identity ("esp32-XXXXXXXXXXXX")
    std::string serial;               // logging/matching only (16 hex digits)
    std::string kid = "1";
    std::string hmac_key_file;        // PATH to the key file — NEVER the key
    std::chrono::seconds handshake_timeout{15};
    std::vector<FountainStep> sequence;   // for `fountainer-cli ... script`
    bool loop = false;                    // restart the sequence when it ends
};

// Missing sections keep their defaults.
struct Config {
    DeviceConfig device;
    TlsConfig tls;
    ConnectionConfig connection;
    LoggingConfig logging;
    FountainConfig fountain;
};

// Loads and VALIDATES; throws std::runtime_error on any violation (§11).
Config load_config(const std::string& path);

// Fully configured, not yet connected client; tls.use_mtls decides whether
// a client certificate is used.
[[nodiscard]] Result<Client> make_client(const Config& config);

}  // namespace fountainer
