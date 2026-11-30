// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Minimalbeispiel (Konzept §1): verbinden, einen Wert typisiert lesen,
// einen Wert schreiben, sauber trennen.
//
//   ./example_simple_client <host> <ca.pem> <client.crt> <client.key>
//       <kid> <hmac_key_datei> [device_id]
#include <iostream>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;

// Ablauf: Sicherheit konfigurieren, verbinden, Druck lesen, Fon_Event_Label
// schreiben, trennen. Exit-Code: 2 = falscher Aufruf, 1 = Fehler bei TLS,
// HMAC-Datei, Verbindung oder Read, sonst 0 — auch wenn der Write scheitert
// oder vom Geraet abgelehnt wird (das wird nur ausgegeben).
int main(int argc, char** argv)
{
    if (argc < 7) {
        std::cerr << "usage: " << argv[0]
                  << " <host> <ca> <crt> <key> <kid> <hmac_file> [device_id]\n";
        return 2;
    }

    // Nur der Host wird angegeben; Port, Pfad und Subprotokoll bleiben auf
    // den Standardwerten des Endpoint.
    Client client{Endpoint{argv[1]}};

    // Lokale Geraete-IP ohne DNS-Namen: Kette gegen die private CA pruefen —
    // explizit, nicht per Heuristik (Konzept §9.2).
    auto tls_status = client.security().set_tls(TlsCredentials::mutual_tls(
        argv[2], argv[3], argv[4],
        EndpointIdentityPolicy::VerifyCertificateChainOnly));
    if (!tls_status) {
        std::cerr << tls_status.error().to_string() << '\n';
        return 1;
    }

    // Optional: nur das Geraet mit dieser device_id akzeptieren.
    if (argc > 7) client.security().set_expected_device_id(argv[7]);

    // HMAC-Schluessel fuer den Fountain-Handshake aus der Datei laden.
    auto hmac = HmacCredentials::from_file(argv[5], argv[6]);
    if (!hmac) {
        std::cerr << hmac.error().to_string() << '\n';
        return 1;
    }
    (void)client.security().set_hmac(std::move(*hmac));

    // connect() ist erst bei Fountain-RUNNING erfolgreich (Konzept §8.2).
    auto connection = client.connect();
    if (!connection) {
        std::cerr << connection.error().to_string() << '\n';
        return 1;
    }
    std::cout << "device=" << connection->device_id
              << " fw=" << connection->firmware_version << '\n';

    // Typisierter Read: Result<float>, kein JSON.
    auto pressure = client.datapoints().read(dp::Fon_Current_Pressure);
    if (!pressure) {
        std::cerr << pressure.error().to_string() << '\n';
        return 1;
    }
    std::cout << "pressure = " << *pressure << " bar\n";

    // Typisierter Write; Remote-Rejection ist KEIN Transportfehler.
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

    // Verbindung schliessen; das Ergebnis wird hier bewusst ignoriert.
    (void)client.disconnect();
    return 0;
}
