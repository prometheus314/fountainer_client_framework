// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Staging/commit workflow for configuration dialogs (concept §11.6/§29):
// change values locally, validate on the client, write atomically; the
// manager automatically uses the readback for the cache.
//
//   ./example_config_editor <host> <ca> <crt> <key> <kid> <hmac_file>
#include <iostream>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;

// Flow: connect, read the pressure limits, stage new min/max values,
// validate and commit. CAUTION: permanently changes Fon_Min_Pressure and
// Fon_Max_Pressure on the device (no restore). Exit code: 2 = wrong usage,
// 1 = error (HMAC file, connection, read, validation, commit) or the device
// rejected the commit, 0 = applied.
int main(int argc, char** argv)
{
    if (argc < 7) {
        std::cerr << "usage: " << argv[0]
                  << " <host> <ca> <crt> <key> <kid> <hmac_file>\n";
        return 2;
    }

    // Set mTLS against the private CA (chain verification only) and the
    // HMAC key. The setters' status values are not evaluated here.
    Client client{Endpoint{argv[1]}};
    (void)client.security().set_tls(TlsCredentials::mutual_tls(
        argv[2], argv[3], argv[4],
        EndpointIdentityPolicy::VerifyCertificateChainOnly));
    auto hmac = HmacCredentials::from_file(argv[5], argv[6]);
    if (!hmac) {
        std::cerr << hmac.error().to_string() << '\n';
        return 1;
    }
    (void)client.security().set_hmac(std::move(*hmac));

    // Blocks until the Fountain session is running.
    auto connection = client.connect();
    if (!connection) {
        std::cerr << connection.error().to_string() << '\n';
        return 1;
    }

    auto& dps = client.datapoints();

    // Read the current configuration in one request.
    auto config = dps.read(dp::Fon_Min_Pressure, dp::Fon_Max_Pressure,
                           dp::Fon_Alert_Low_Pressure, dp::Fon_Alert_High_Pressure);
    if (!config) {
        std::cerr << config.error().to_string() << '\n';
        return 1;
    }
    const auto min = config->get(dp::Fon_Min_Pressure);
    const auto max = config->get(dp::Fon_Max_Pressure);
    if (min && max) {
        std::cout << "current min=" << *min << " max=" << *max << '\n';
    }

    // "UI edits": stage first, nothing goes onto the network.
    (void)dps.stage(dp::Fon_Min_Pressure, 2.1f);
    (void)dps.stage(dp::Fon_Max_Pressure, 3.6f);

    // Client-side pre-validation (the firmware remains authoritative).
    if (auto validation = dps.validate_staged(); !validation) {
        std::cerr << "validation: " << validation.error().to_string() << '\n';
        dps.discard_staged();
        return 1;
    }

    // Commit: handle transport errors and rejection by the device
    // separately; a warning from the device is printed in addition.
    if (dps.has_staged_changes()) {
        auto commit = dps.commit();   // atomic dp_write batch
        if (!commit) {
            std::cerr << commit.error().to_string() << '\n';
            return 1;
        }
        if (!commit->applied()) {
            std::cerr << "device rejected:\n";
            for (const auto& error : commit->errors) {
                std::cerr << "  " << error.datapoint << ": " << error.reason << '\n';
            }
            return 1;
        }
        std::cout << "applied";
        if (commit->warning) std::cout << " (warning: " << *commit->warning << ")";
        std::cout << '\n';
    }

    // Close the connection; the result is deliberately ignored here.
    (void)client.disconnect();
    return 0;
}
