// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Staging/Commit-Workflow fuer Konfigurationsdialoge (Konzept §11.6/§29):
// Werte lokal aendern, clientseitig validieren, atomar schreiben, Readback
// nutzt der Manager automatisch fuer den Cache.
//
//   ./example_config_editor <host> <ca> <crt> <key> <kid> <hmac_file>
#include <iostream>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;

// Ablauf: verbinden, Druckgrenzen lesen, neue Min/Max-Werte stagen,
// validieren und committen. ACHTUNG: aendert Fon_Min_Pressure und
// Fon_Max_Pressure am Geraet dauerhaft (kein Restore). Exit-Code: 2 =
// falscher Aufruf, 1 = Fehler (HMAC-Datei, Verbindung, Read, Validierung,
// Commit) oder Geraet hat den Commit abgelehnt, 0 = uebernommen.
int main(int argc, char** argv)
{
    if (argc < 7) {
        std::cerr << "usage: " << argv[0]
                  << " <host> <ca> <crt> <key> <kid> <hmac_file>\n";
        return 2;
    }

    // mTLS gegen die private CA (nur Kettenpruefung) und HMAC-Schluessel
    // setzen. Die Statuswerte der Setter werden hier nicht ausgewertet.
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

    // Blockiert, bis die Fountain-Session laeuft.
    auto connection = client.connect();
    if (!connection) {
        std::cerr << connection.error().to_string() << '\n';
        return 1;
    }

    auto& dps = client.datapoints();

    // Aktuelle Konfiguration in einem Request lesen.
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

    // "UI-Edits": erst stagen, nichts geht aufs Netz.
    (void)dps.stage(dp::Fon_Min_Pressure, 2.1f);
    (void)dps.stage(dp::Fon_Max_Pressure, 3.6f);

    // Clientseitige Vorvalidierung (autoritativ bleibt die Firmware).
    if (auto validation = dps.validate_staged(); !validation) {
        std::cerr << "validation: " << validation.error().to_string() << '\n';
        dps.discard_staged();
        return 1;
    }

    // Commit: Transportfehler und Ablehnung durch das Geraet getrennt
    // behandeln; eine Warnung des Geraets wird zusaetzlich ausgegeben.
    if (dps.has_staged_changes()) {
        auto commit = dps.commit();   // atomarer dp_write-Batch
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

    // Verbindung schliessen; das Ergebnis wird hier bewusst ignoriert.
    (void)client.disconnect();
    return 0;
}
