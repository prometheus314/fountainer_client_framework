// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Polling + Subscriptions (Konzept §13/§14): ein Scheduler buendelt die
// faelligen Datenpunkte; die Anwendung liest aus dem Cache bzw. bekommt
// typisierte Change-Callbacks.
//
//   ./example_polling_client <host> <ca> <crt> <key> <kid> <hmac_file>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

namespace {
// Wird vom SIGINT-Handler gesetzt und beendet die Warteschleife in main.
volatile std::sig_atomic_t g_stop = 0;
}

// Ablauf: verbinden, Alert- und Druck-Callbacks anmelden, Polling starten
// und bis Ctrl-C laufen lassen; danach letzten Cache-Wert und Poll-Statistik
// ausgeben. Exit-Code: 2 = falscher Aufruf, 1 = HMAC-Datei oder Verbindung
// fehlgeschlagen, sonst 0.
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

    // Spontane Geraeteereignisse sind Domaenenobjekte, keine Logzeilen.
    auto alerts = client.events().on_device_alert([](const DeviceAlert& alert) {
        std::cerr << "ALERT " << alert.code << " " << alert.detail << '\n';
    });

    // Typisierte Wertaenderung.
    auto pressure = client.datapoints().subscribe(
        dp::Fon_Current_Pressure, [](const DatapointChange<float>& change) {
            std::cout << "pressure=" << change.value << '\n';
        });

    // Poll-Plan: schnelle Prozesswerte jede Sekunde, Statuswerte alle 5 s,
    // Stammdaten einmalig (nach start() bzw. nach jedem Reconnect).
    auto& poll = client.polling();
    poll.every(1s, dp::Fon_Current_Pressure, dp::Fon_Current_State,
               dp::Fon_Relay_Output);
    poll.every(5s, dp::System_RSSI, dp::System_Uptime, dp::Fon_Fault_Code);
    poll.once(dp::Device_Serial_Number, dp::Device_SW_Version);
    poll.start();

    // Bis Ctrl-C warten; die Callbacks oben liefern derweil die Ausgabe.
    std::signal(SIGINT, [](int) { g_stop = 1; });
    while (!g_stop) std::this_thread::sleep_for(200ms);

    // Cache-Zugriff: nie Netzwerk, immer sofort (Konzept §11.5).
    if (auto cached = client.datapoints().cached(dp::Fon_Current_Pressure)) {
        std::cout << "last pressure: " << cached->value << " ("
                  << to_string(cached->quality) << ")\n";
    }

    // Zeigt die Buendelung: Zahl der Requests gegen gebuendelte Punkte.
    const auto stats = poll.stats();
    std::cout << "requests=" << stats.requests
              << " coalesced=" << stats.coalesced_points << '\n';

    (void)client.disconnect();
    return 0;
}
