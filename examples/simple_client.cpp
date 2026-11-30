// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Minimal example (concept §1): connect, read one typed value, write one
// value, disconnect cleanly.
//
//   ./example_simple_client <host> <ca.pem> <client.crt> <client.key>
//       <kid> <hmac_key_file> [device_id]
#include <iostream>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;

// Flow: configure security, connect, read the pressure, write
// Fon_Event_Label, disconnect. Exit code: 2 = wrong usage, 1 = error in TLS,
// HMAC file, connection or read, otherwise 0 — even if the write fails or is
// rejected by the device (that is only printed).
int main(int argc, char** argv)
{
    if (argc < 7) {
        std::cerr << "usage: " << argv[0]
                  << " <host> <ca> <crt> <key> <kid> <hmac_file> [device_id]\n";
        return 2;
    }

    // Only the host is given; port, path and subprotocol stay at the
    // Endpoint defaults.
    Client client{Endpoint{argv[1]}};

    // Local device IP without a DNS name: verify the chain against the
    // private CA — explicitly, not by heuristic (concept §9.2).
    auto tls_status = client.security().set_tls(TlsCredentials::mutual_tls(
        argv[2], argv[3], argv[4],
        EndpointIdentityPolicy::VerifyCertificateChainOnly));
    if (!tls_status) {
        std::cerr << tls_status.error().to_string() << '\n';
        return 1;
    }

    // Optional: accept only the device with this device_id.
    if (argc > 7) client.security().set_expected_device_id(argv[7]);

    // Load the HMAC key for the Fountain handshake from the file.
    auto hmac = HmacCredentials::from_file(argv[5], argv[6]);
    if (!hmac) {
        std::cerr << hmac.error().to_string() << '\n';
        return 1;
    }
    (void)client.security().set_hmac(std::move(*hmac));

    // connect() only succeeds at Fountain RUNNING (concept §8.2).
    auto connection = client.connect();
    if (!connection) {
        std::cerr << connection.error().to_string() << '\n';
        return 1;
    }
    std::cout << "device=" << connection->device_id
              << " fw=" << connection->firmware_version << '\n';

    // Typed read: Result<float>, no JSON.
    auto pressure = client.datapoints().read(dp::Fon_Current_Pressure);
    if (!pressure) {
        std::cerr << pressure.error().to_string() << '\n';
        return 1;
    }
    std::cout << "pressure = " << *pressure << " bar\n";

    // Typed write; a remote rejection is NOT a transport error.
    auto write = client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
    if (!write) {
        std::cerr << write.error().to_string() << '\n';
    } else if (!write->applied()) {
        for (const auto& error : write->errors) {
            std::cerr << error.datapoint << ": " << error.reason << '\n';
        }
    } else {
        std::cout << "Fon_Event_Label written, readback ok\n";
    }

    // Close the connection; the result is deliberately ignored here.
    (void)client.disconnect();
    return 0;
}
