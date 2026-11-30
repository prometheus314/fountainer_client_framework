// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Loading and validating the JSON configuration (load_config).
#include "fountainer/config.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "fountainer/protocol/fountain_messages.hpp"

namespace fountainer {

namespace {

// Existence only, no read or content check.
void require_file(const std::string& path, const std::string& what)
{
    if (path.empty()) {
        throw std::runtime_error(what + " not configured");
    }
    if (!std::filesystem::exists(path)) {
        throw std::runtime_error(what + " does not exist: " + path);
    }
}

// A value of the wrong JSON type raises a json::exception, which
// load_config() converts.
std::chrono::seconds read_seconds(const nlohmann::json& json,
                                  const std::string& key,
                                  std::chrono::seconds fallback)
{
    return std::chrono::seconds(
        json.value(key, static_cast<std::int64_t>(fallback.count())));
}

// All validate_* functions throw std::runtime_error on the first violation,
// naming the offending configuration key.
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

// Check the log level strictly here — log::set_level() would silently
// ignore an unknown name.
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

void validate_fountain(const FountainConfig& fountain)
{
    if (!fountain.enabled) return;

    if (fountain.device_id.empty()) {
        throw std::runtime_error("fountain.device_id is missing");
    }
    if (fountain.kid.empty()) {
        throw std::runtime_error("fountain.kid is missing");
    }
    // Only existence/path here; the CONTENT is checked by
    // HmacCredentials::from_file() before the first connect.
    require_file(fountain.hmac_key_file, "fountain.hmac_key_file");
    if (fountain.handshake_timeout <= std::chrono::seconds::zero()) {
        throw std::runtime_error("fountain.handshake_timeout_s must be > 0");
    }
    for (const auto& step : fountain.sequence) {
        validate_step(step);
    }
}

// Order (and thus the violation reported first): device, tls,
// connection, logging, fountain.
void validate(const Config& config)
{
    validate_device(config.device);
    validate_tls(config.tls);
    validate_connection(config.connection);
    validate_logging(config.logging);
    validate_fountain(config.fountain);
}

// All parse_* functions fill missing keys with the default.
// The port is first read as int and range-checked so that the cast to
// uint16_t truncates nothing.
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

// For backward compatibility verify_hostname may also be a JSON bool, which
// is mapped to "on"/"off".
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

FountainStep parse_step(const nlohmann::json& json)
{
    FountainStep step;
    step.type = json.value("type", "");
    step.body = json.value("body", nlohmann::json::object());
    step.delay = std::chrono::milliseconds(json.value("delay_ms", 0));
    step.timeout = std::chrono::seconds(json.value("timeout_s", 10));
    return step;
}

// The mere presence of the section enables Fountain.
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

    // Outside the try: validation errors are already runtime_error and
    // must not be relabelled as "invalid JSON".
    validate(config);
    return config;
}

namespace {

// Heuristic for verify_hostname=auto: only digits and dots (IPv4) or a
// colon (IPv6) count as an IP address rather than a DNS name.
bool is_ip_literal(const std::string& host)
{
    return host.find_first_not_of("0123456789.") == std::string::npos ||
           host.find(':') != std::string::npos;
}

// Translates tls.verify_hostname into the identity policy: "off", and
// "auto" with an IP address, only check the chain against the private CA
// (DHCP device IP without IP SAN); otherwise the DNS name is checked too.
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
    // verify_peer=false turns off certificate verification of the peer
    // entirely — only via the option explicitly named "unsafe".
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
