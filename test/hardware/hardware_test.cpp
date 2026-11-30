// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// hardware_test.cpp — umfangreicher HARDWARE-Test gegen ein echtes Geraet,
// komplett ueber die Public API (Konzept §25: Tests benutzen dieselbe API wie
// die spaetere Anwendung).
//
//   hardware_test <config.json> [--allow-missing]
//
// --allow-missing: Firmware ist AELTER als der Katalog. Punkte, die das
// Geraet nicht liefert, sind dann nur WARN und bleiben bei den Grenzwert-
// Schreibtests aussen vor. Ohne die Option ist jeder fehlende Punkt ein FAIL.
//
// Ablauf (Safe-Matrix, Konzept §25.1/§26):
//   1  Verbindung: connect() == Fountain RUNNING, ConnectionInfo
//   2  connect()-Idempotenz (bereits Ready -> sofortige Antwort)
//   3  read_all(): alle Datenpunkte, Plausibilitaet je Punkt
//   4  Typisierte Reads, Cache-Semantik
//   5  Baseline aller RW-Punkte sichern (RestoreGuard)
//   6  Same-Value-Writes (Netzwerkpunkte: sicher, echte Mutation nur im Labor)
//   7  GRENZWERTE: alle numerischen RW-Punkte atomar auf min, dann max
//   8  Negativtests (Firmware-Validierung via raw): unknown_name, read_only,
//      type_mismatch, out_of_range, too_long; Batch-Atomizitaet
//   9  Staging/Commit
//  10  Commands: set_state Off/Auto, unbekanntes Kommando
//  11  Logs: read, read_previous, read_all (Pagination), flush
//  12  Polling + Subscriptions (Realtime-Werte, Change-Callbacks)
//  13  Request-Timeout als typisierter Fehler
//  14  Baseline restaurieren + finaler Abgleich
//
// NICHT enthalten (bewusst, ohne explizite Freigabe): reboot, wd_fault,
// link_fault, Network_Save 1-4, Log_Command 1/2, echte Netzwerk-Mutation,
// Firmware-Upgrade.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fountainer/client.hpp>
#include <fountainer/config.hpp>
#include <fountainer/datapoints/constraints.hpp>
#include <fountainer/datapoints/generated.hpp>
#include <fountainer/datapoints/restore_guard.hpp>
#include <fountainer/logging/logger.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

namespace {

// ---------------------------------------------------------------------------
// Mini-Testharness
// ---------------------------------------------------------------------------

// Zaehler ueber den gesamten Lauf. Nur fail > 0 macht den Exit-Code des
// Tests zu 1; WARN und SKIP sind rein informativ.
struct Score {
    int pass = 0;
    int fail = 0;
    int warn = 0;
    int skip = 0;
} g_score;

// Eine Einzelpruefung: zaehlt PASS oder FAIL und gibt die Zeile aus. detail
// erscheint nur im Fehlerfall (z. B. Fehlertext oder Ist-/Sollwert). Ein
// FAIL bricht den Lauf nicht ab — der Test laeuft bis zum Restore weiter.
void check(bool ok, const std::string& what, const std::string& detail = {})
{
    if (ok) {
        g_score.pass++;
        std::printf("  PASS  %s\n", what.c_str());
    } else {
        g_score.fail++;
        std::printf("  FAIL  %s%s%s\n", what.c_str(), detail.empty() ? "" : " — ",
                    detail.c_str());
    }
}

// Auffaelligkeit ohne Einfluss auf das Testergebnis (z. B. Wert ausserhalb
// des Katalogbereichs, abweichender Readback eines einzelnen Punkts).
void warn(const std::string& what, const std::string& detail = {})
{
    g_score.warn++;
    std::printf("  WARN  %s%s%s\n", what.c_str(), detail.empty() ? "" : " — ",
                detail.c_str());
}

// Vermerkt einen bewusst NICHT ausgefuehrten Schritt (destruktiv oder nur
// mit expliziter Freigabe), damit er im Protokoll sichtbar bleibt.
void skip(const std::string& what)
{
    g_score.skip++;
    std::printf("  SKIP  %s\n", what.c_str());
}

// Ueberschrift eines Testabschnitts in der Ausgabe.
void section(const char* title) { std::printf("\n== %s ==\n", title); }

// Schreibergebnis als Text fuer die FAIL-Ausgabe: Transportfehler, "applied"
// oder "rejected:" mit allen vom Geraet genannten Punkt=Grund-Paaren.
std::string describe(const Result<WriteResult>& result)
{
    if (!result.has_value()) return result.error().to_string();
    if (result->applied()) return "applied";
    std::string out = "rejected:";
    for (const auto& error : result->errors) {
        out += " " + error.datapoint + "=" + error.reason;
    }
    return out;
}

// Numerischen Datenpunktwert (beliebiger Wire-Typ) fuer Bereichsvergleiche
// nach double wandeln; Strings ergeben 0.0 und werden vom Aufrufer vorher
// ueber descriptor.numeric() ausgeschlossen.
double as_double(const DatapointValue& value)
{
    return std::visit(
        [](const auto& typed) -> double {
            using T = std::decay_t<decltype(typed)>;
            if constexpr (std::is_same_v<T, std::string>) return 0.0;
            else return static_cast<double>(typed);
        },
        value);
}

// Punkte, die NIE automatisch beschrieben werden (Kommando-/Netzwerkpunkte
// und Pumpensteuerung — Konzept §26).
// Fon_Pump_Command und Script_Command sind selbstloeschende Kommandos:
// ein Schreibzugriff SCHALTET (5 = Restart) und liest sich als 0 zurueck.
const std::set<std::string> kNoWrite = {
    "Network_Save", "Log_Command", "Fon_Pump_Command", "Script_Command",
};
// Punkte, die nur mit ihrem AKTUELLEN Wert zurueckgeschrieben werden
// (Abschnitt 6): der Schreibpfad wird geprueft, ohne Netzwerkkonfiguration
// oder Pumpenverhalten des Geraets zu veraendern.
const std::set<std::string> kSameValueOnly = {
    "Network_SSID",       "Network_Server_Port", "Network_Server",
    "Network_Password",   "Network_DHCP",        "Network_IP_Address",
    "Network_Subnetmask", "Network_Gateway",     "Fon_Pressure_Manual",
    "Fon_Pressure_Value", "Fon_Fault_Ack",
};

// Die Druckkette ist cross-field-gekoppelt (AlertLow < Min < Max < AlertHigh,
// dp_constraints_ok in der Firmware) — reine Per-Punkt-Extreme sind dort
// in sich widerspruechlich und werden als KETTE getestet.
const std::set<std::string> kConstraintChain = {
    "Fon_Alert_Low_Pressure", "Fon_Min_Pressure", "Fon_Max_Pressure",
    "Fon_Alert_High_Pressure",
};

// Waehlt die Punkte fuer den Grenzwerttest (Abschnitt 7): schreibbar,
// numerisch, mit min UND max im Katalog — und in keiner der drei
// Ausnahmelisten oben.
bool boundary_candidate(const DatapointDescriptor& d)
{
    if (d.access != Access::ReadWrite) return false;
    if (!d.numeric()) return false;
    if (std::isnan(d.min) || std::isnan(d.max)) return false;
    if (kNoWrite.count(std::string(d.name)) != 0) return false;
    if (kSameValueOnly.count(std::string(d.name)) != 0) return false;
    if (kConstraintChain.count(std::string(d.name)) != 0) return false;
    return true;
}

// Baut aus einer Zahl einen Wert im Wire-Typ des Datenpunkts: F32 bleibt
// Gleitkomma, alle anderen Typen werden zuerst auf eine Ganzzahl gekuerzt.
// Fehler, wenn der Katalog-Codec die Zahl fuer diesen Typ nicht annimmt.
Result<DatapointValue> numeric_value(const DatapointDescriptor& d, double number)
{
    return value_from_json(d, d.type == DatapointType::F32
                                  ? nlohmann::json(number)
                                  : nlohmann::json(static_cast<std::int64_t>(number)));
}

}  // namespace

// Fuehrt die 14 Abschnitte der Safe-Matrix nacheinander gegen das Geraet aus
// der Config aus. Exit-Code: 0 = kein FAIL, 1 = mindestens ein FAIL oder
// Abbruch an einer Voraussetzung (Builder, connect, read_all, Baseline),
// 2 = Aufruf-/Konfigurationsfehler (Argument, Config-Datei, HMAC-Schluessel).
int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <config.json> [--allow-missing]\n";
        return 2;
    }
    const bool allow_missing = argc > 2 && std::string(argv[2]) == "--allow-missing";

    // Config laden; ein Lade-/Parsefehler beendet den Test vor jedem
    // Geraetekontakt.
    Config config;
    try {
        config = load_config(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "config: " << e.what() << '\n';
        return 2;
    }
    log::set_level(log::Level::Warn);   // Testausgabe soll dominieren

    // -----------------------------------------------------------------------
    section("1. Verbindung (Builder-API, connect == Fountain RUNNING)");
    // -----------------------------------------------------------------------
    // Geprueft wird der komplette Verbindungsaufbau ueber den Builder: mTLS
    // (nur Kettenpruefung gegen die private CA), HMAC-Handshake und die
    // Bindung an die erwartete device_id. Ohne Client oder ohne RUNNING
    // endet der Test hier, weil alle weiteren Abschnitte darauf aufbauen.

    auto hmac = HmacCredentials::from_file(config.fountain.kid,
                                           config.fountain.hmac_key_file);
    if (!hmac) {
        std::cerr << hmac.error().to_string() << '\n';
        return 2;
    }

    auto built =
        Client::builder(Endpoint{config.device.host, config.device.port,
                                 config.device.path, config.device.subprotocol})
            .with_tls(TlsCredentials::mutual_tls(
                config.tls.ca_file, config.tls.client_cert_file,
                config.tls.client_key_file,
                EndpointIdentityPolicy::VerifyCertificateChainOnly))
            .with_hmac(std::move(*hmac))
            .with_expected_device(config.fountain.device_id)
            .with_reconnect({.enabled = true})
            .build();
    check(built.has_value(), "Builder erzeugt Client",
          built ? "" : built.error().to_string());
    if (!built) return 1;
    Client client = std::move(*built);

    // connect() blockiert bis zur laufenden Fountain-Session; die Dauer wird
    // nur protokolliert, nicht bewertet.
    const auto t_connect = std::chrono::steady_clock::now();
    auto info = client.connect();
    check(info.has_value(), "connect() erreicht RUNNING",
          info ? "" : info.error().to_string());
    if (!info) return 1;
    const auto connect_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t_connect)
                                .count();
    std::printf("        device=%s serial=%s fw=%s hw=%s (%lld ms)\n",
                info->device_id.c_str(), info->serial.c_str(),
                info->firmware_version.c_str(), info->hardware_revision.c_str(),
                static_cast<long long>(connect_ms));

    // Die ConnectionInfo aus dem Handshake muss zur Config passen: device_id,
    // Seriennummer, Protokoll v2, nicht-leere Firmware-Version, HMAC-SHA256
    // mit der konfigurierten KID; der Client muss danach Ready melden.
    check(info->device_id == config.fountain.device_id, "ConnectionInfo.device_id");
    check(info->serial == config.fountain.serial, "ConnectionInfo.serial",
          info->serial + " != " + config.fountain.serial);
    check(info->protocol_version == 2, "Protokollversion v2");
    check(!info->firmware_version.empty(), "Firmware-Version vorhanden");
    check(info->auth_scheme == "hmac-sha256" && info->auth_kid == config.fountain.kid,
          "Auth-Scheme/KID ausgehandelt");
    check(client.ready() && client.state() == ClientState::Ready,
          "ClientState::Ready");

    // -----------------------------------------------------------------------
    section("2. connect()-Idempotenz");
    // -----------------------------------------------------------------------
    // Ein zweites connect() auf dem bereits verbundenen Client darf weder
    // scheitern noch eine andere Geraeteidentitaet liefern.
    auto again = client.connect();
    check(again.has_value() && again->device_id == info->device_id,
          "erneutes connect() liefert sofort dieselbe ConnectionInfo");

    // -----------------------------------------------------------------------
    section("3. read_all(): Vollstaendigkeit + Plausibilitaet aller Datenpunkte");
    // -----------------------------------------------------------------------
    // Erwartung: das Geraet liefert genau die kDatapointCount Punkte des
    // generierten Katalogs — also passt die Firmware zum Katalogstand. Ohne
    // erfolgreiches read_all() wird abgebrochen.
    auto all = client.datapoints().read_all();
    check(all.has_value(), "read_all()", all ? "" : all.error().to_string());
    if (!all) return 1;

    const std::string delivered =
        "erhalten: " + std::to_string(all->size()) + " von " +
        std::to_string(kDatapointCount) + ", unbekannt: " +
        std::to_string(all->unknown().size());
    if (allow_missing && all->size() < kDatapointCount) {
        warn("Firmware liefert weniger Punkte als der Katalog", delivered);
    } else {
        check(all->size() == kDatapointCount,
              "alle " + std::to_string(kDatapointCount) + " Datenpunkte geliefert",
              delivered);
    }

    // Jeden Katalogpunkt einzeln abgleichen: ein fehlender Punkt ist ein
    // FAIL, ein Wert ausserhalb seines Katalogbereichs nur eine WARN-Zeile.
    // unsupported: Namen, die dieses Geraet nicht kennt (spaeter von den
    // Schreibtests ausgenommen).
    std::set<std::string> unsupported;
    std::size_t missing = 0, bounds_violations = 0;
    for (const auto& descriptor : catalog::all()) {
        const DatapointValue* value = all->find(descriptor.name);
        if (value == nullptr) {
            missing++;
            unsupported.emplace(descriptor.name);
            std::printf("        FEHLT: %.*s\n", int(descriptor.name.size()),
                        descriptor.name.data());
            continue;
        }
        // Typ stimmt (sonst haette der Codec ihn verworfen). Zusaetzlich:
        // liegt der Wert im eigenen Katalog-Wertebereich?
        if (descriptor.numeric() &&
            (!std::isnan(descriptor.min) || !std::isnan(descriptor.max))) {
            const double number = as_double(*value);
            if ((!std::isnan(descriptor.min) && number < descriptor.min) ||
                (!std::isnan(descriptor.max) && number > descriptor.max)) {
                bounds_violations++;
                warn(std::string(descriptor.name) + " ausserhalb [min,max]",
                     to_display_string(descriptor, *value));
            }
        }
    }
    if (!(allow_missing && missing > 0)) check(missing == 0, "kein Datenpunkt fehlt");
    if (bounds_violations == 0) check(true, "alle Werte in ihren Katalog-Grenzen");

    // Gezielte Plausibilitaet einzelner Werte
    // (Seriennummer und SW-Version gegen Config bzw. Handshake, Build-Zeit,
    // Uptime, freier Speicher, RSSI, Temperatur, Link-Score, Druck — jeweils
    // gegen grosszuegige feste Grenzen; ein fehlender Wert ist ein FAIL).
    {
        auto serial = all->get(dp::Device_Serial_Number);
        char expected[17];
        std::snprintf(expected, sizeof expected, "%016llX",
                      std::strtoull(config.fountain.serial.c_str(), nullptr, 16));
        check(serial && *serial == std::strtoull(expected, nullptr, 16),
              "Device_Serial_Number == Konfiguration");

        auto sw = all->get(dp::Device_SW_Version);
        check(sw && *sw == info->firmware_version,
              "Device_SW_Version == hello.fw_version",
              sw ? *sw + " != " + info->firmware_version : "fehlt");

        auto build = all->get(dp::Device_Build_Version);
        check(build && *build > 1'500'000'000'000ULL && *build < 2'500'000'000'000ULL,
              "Device_Build_Version ist plausibler ms-Unix-Zeitstempel");

        auto uptime = all->get(dp::System_Uptime);
        check(uptime && *uptime > 0 && *uptime < 90u * 24 * 3600,
              "System_Uptime plausibel (0 < t < 90 Tage)",
              uptime ? std::to_string(*uptime) + " s" : "fehlt");

        auto mem = all->get(dp::System_Memory_Free);
        check(mem && *mem > 10'000 && *mem < 20'000'000,
              "System_Memory_Free plausibel",
              mem ? std::to_string(*mem) + " B" : "fehlt");

        auto rssi = all->get(dp::System_RSSI);
        check(rssi && *rssi >= -100 && *rssi < 0, "System_RSSI plausibel (-100..0)",
              rssi ? std::to_string(*rssi) + " dBm" : "fehlt");

        auto temperature = all->get(dp::System_Temperature);
        check(temperature && *temperature > -20.0f && *temperature < 90.0f,
              "System_Temperature plausibel",
              temperature ? std::to_string(*temperature) : "fehlt");

        auto link = all->get(dp::Net_Link_Score);
        check(link && *link <= 100, "Net_Link_Score 0..100");

        auto pressure = all->get(dp::Fon_Current_Pressure);
        check(pressure && *pressure > -1.0f && *pressure < 50.0f,
              "Fon_Current_Pressure plausibel",
              pressure ? std::to_string(*pressure) + " bar" : "fehlt");
    }

    // -----------------------------------------------------------------------
    section("4. Typisierte Reads + Cache-Semantik");
    // -----------------------------------------------------------------------
    // Reine Lesezugriffe: typisierter Einzel-Read, Multi-Read (3 Punkte,
    // Snapshot mit 3 Werten), Uptime nach 1,1 s Pause nicht kleiner als
    // zuvor, cached() mit Wert/Qualitaet/Quelle des letzten Reads und die
    // namensbasierte Laufzeit-API.
    auto uptime1 = client.datapoints().read(dp::System_Uptime);
    check(uptime1.has_value(), "typisierter Einzel-Read (Result<uint32_t>)");

    auto multi = client.datapoints().read(dp::System_Uptime, dp::System_RSSI,
                                          dp::Fon_Current_State);
    check(multi.has_value() && multi->size() == 3,
          "typisierter Multi-Read in EINEM Request");

    std::this_thread::sleep_for(1100ms);
    auto uptime2 = client.datapoints().read(dp::System_Uptime);
    check(uptime1 && uptime2 && *uptime2 >= *uptime1,
          "System_Uptime monoton steigend",
          uptime1 && uptime2
              ? std::to_string(*uptime1) + " -> " + std::to_string(*uptime2)
              : "read fehlgeschlagen");

    auto cached = client.datapoints().cached(dp::System_Uptime);
    check(cached && uptime2 && cached->value == *uptime2 &&
              cached->quality == DataQuality::Good &&
              cached->source == DatapointSource::ExplicitRead,
          "cached() liefert letzten Read ohne Netzwerkzugriff");

    auto dynamic_read = client.datapoints().read("Fon_Current_State");
    check(dynamic_read.has_value(), "dynamische Laufzeit-API read(\"name\")");

    // -----------------------------------------------------------------------
    section("5. Baseline aller RW-Punkte sichern (RestoreGuard)");
    // -----------------------------------------------------------------------
    // SICHERHEITSVORKEHRUNG fuer alle folgenden Schreibtests: der Guard liest
    // jetzt die Werte aller schreibbaren Punkte (ohne die Kommando-Punkte)
    // und schreibt sie in Abschnitt 14 zurueck — bei vorzeitigem Verlassen
    // von main uebernimmt das sein Destruktor (best effort). Ohne Baseline
    // wird nichts geschrieben: Abbruch.
    auto guard = DatapointRestoreGuard::capture_all_writable(
        client.datapoints(), {"Network_Save", "Log_Command"});
    check(guard.has_value(), "Baseline gesichert",
          guard ? std::to_string(guard->baseline().size()) + " Punkte"
                : guard.error().to_string());
    if (!guard) return 1;

    // -----------------------------------------------------------------------
    section("6. Same-Value-Writes (sichere Netzwerk-/Pumpenpunkte)");
    // -----------------------------------------------------------------------
    // Die heiklen Punkte aus kSameValueOnly werden in EINEM Batch mit ihren
    // Baseline-Werten zurueckgeschrieben. Erwartung: applied und ein
    // Readback, das jeden geschriebenen Wert unveraendert zurueckgibt; eine
    // Warnung des Geraets (z. B. Speichern fehlgeschlagen) wird nur gemeldet.
    {
        DatapointWriteSet same;
        std::size_t count = 0;
        for (const auto& name : kSameValueOnly) {
            const DatapointValue* value = guard->baseline().find(name);
            if (value == nullptr) continue;
            if (auto status = same.set(name, *value); status) count++;
        }
        auto written = client.datapoints().write(same);
        check(written.has_value() && written->applied(),
              "Same-Value-Batch (" + std::to_string(count) + " Punkte) applied",
              describe(written));
        if (written && written->warning) {
            warn("dp_write warning", *written->warning);
        }
        if (written && written->applied()) {
            bool readback_ok = true;
            for (const auto& [name, value] : same.values()) {
                const DatapointValue* echoed = written->readback.find(name);
                if (echoed == nullptr || *echoed != value) readback_ok = false;
            }
            check(readback_ok, "Readback identisch zu geschriebenen Werten");
        }
    }

    // -----------------------------------------------------------------------
    section("7. GRENZWERTE: alle numerischen RW-Punkte auf min und max");
    // -----------------------------------------------------------------------
    // Drei Teile: (a) alle Kandidaten atomar auf ihr Katalog-Minimum, dann
    // auf ihr Maximum — die Firmware muss die Grenzen selbst annehmen;
    // (b) Werte knapp ausserhalb muessen von der Firmware abgelehnt werden;
    // (c) die gekoppelte Druckkette als Ganzes. Die Extremwerte bleiben bis
    // zum Restore in Abschnitt 14 auf dem Geraet stehen.
    {
        // Kandidaten aus dem Katalog sammeln; weniger als 25 deutet auf
        // einen kaputten Filter oder Katalog hin.
        std::vector<const DatapointDescriptor*> candidates;
        for (const auto& descriptor : catalog::all()) {
            if (!boundary_candidate(descriptor)) continue;
            if (unsupported.contains(std::string(descriptor.name))) continue;
            candidates.push_back(&descriptor);
        }
        std::printf("        %zu Grenzwert-Kandidaten\n", candidates.size());
        check(candidates.size() >= 25, "genuegend Grenzwert-Kandidaten gefunden");

        // (a) Je ein Batch fuer MIN und MAX. Erwartung: applied und ein
        // Readback, das fuer jeden Punkt exakt den Grenzwert zeigt.
        for (const double edge : {0.0, 1.0}) {   // 0.0 = min, 1.0 = max
            DatapointWriteSet batch;
            for (const auto* d : candidates) {
                const double target = edge == 0.0 ? d->min : d->max;
                auto value = numeric_value(*d, target);
                if (!value) {
                    warn("Grenzwert nicht kodierbar", std::string(d->name));
                    continue;
                }
                (void)batch.set(std::string(d->name), std::move(*value));
            }
            auto written = client.datapoints().write(batch);
            const char* label = edge == 0.0 ? "MIN" : "MAX";
            check(written.has_value() && written->applied(),
                  std::string("atomarer ") + label + "-Batch applied",
                  describe(written));
            if (written && written->applied()) {
                std::size_t mismatches = 0;
                for (const auto& [name, value] : batch.values()) {
                    const DatapointValue* echoed = written->readback.find(name);
                    if (echoed == nullptr || *echoed != value) {
                        mismatches++;
                        warn(std::string(label) + "-Readback weicht ab", name);
                    }
                }
                check(mismatches == 0,
                      std::string(label) + "-Readback aller Punkte exakt");
            }
        }

        // Ausserhalb der Grenzen: fuer jeden Kandidaten max+Schritt einzeln
        // testen waere langsam — repraesentative Auswahl quer durch die Typen.
        // Eine Probe = Datenpunkt plus ein Wert knapp ausserhalb seiner
        // Grenzen (max + Schritt; min - Schritt nur, wo der Typ das zulaesst).
        struct OorProbe {
            const DatapointDescriptor* d;
            double value;
        };
        std::vector<OorProbe> probes;
        for (const auto* d : candidates) {
            const double step = d->type == DatapointType::F32 ? 0.5 : 1.0;
            probes.push_back({d, d->max + step});
            if (d->min > 0 || d->type == DatapointType::I16) {
                probes.push_back({d, d->min - step});
            }
            if (probes.size() >= 10) break;
        }
        // (b) Jede Probe einzeln senden. Erwartung: status "rejected" fuer
        // ALLE Proben — eine angenommene Probe waere ein FAIL.
        std::size_t rejected = 0;
        for (const auto& probe : probes) {
            // raw: die Client-Vorvalidierung wuerde das sonst abfangen —
            // hier soll die FIRMWARE ablehnen (Konzept §11.7).
            protocol::RequestSpec spec;
            spec.type = "dp_write";
            spec.body = {{"dp", {{std::string(probe.d->name), probe.value}}}};
            auto response = client.raw().request(std::move(spec));
            if (response && response->value("status", "") == "rejected") rejected++;
        }
        check(rejected == probes.size(),
              "Firmware lehnt out_of_range ab (" + std::to_string(rejected) + "/" +
                  std::to_string(probes.size()) + ")");

        // --- Druckkette: cross-field-konforme Extreme als KETTE -----------
        // (c) Alle vier Punkte gemeinsam nahe an das untere und danach nahe
        // an das obere Ende schieben; beide Batches halten die Reihenfolge
        // der Kette ein und muessen applied sein.
        {
            DatapointWriteSet chain_min;
            chain_min.set(dp::Fon_Alert_Low_Pressure, 0.0f);
            chain_min.set(dp::Fon_Min_Pressure, 0.01f);
            chain_min.set(dp::Fon_Max_Pressure, 0.02f);
            chain_min.set(dp::Fon_Alert_High_Pressure, 0.03f);
            auto low = client.datapoints().write(chain_min);
            check(low.has_value() && low->applied(),
                  "Druckkette nahe Minimum (aufsteigend) applied", describe(low));

            DatapointWriteSet chain_max;
            chain_max.set(dp::Fon_Alert_Low_Pressure, 9.97f);
            chain_max.set(dp::Fon_Min_Pressure, 9.98f);
            chain_max.set(dp::Fon_Max_Pressure, 9.99f);
            chain_max.set(dp::Fon_Alert_High_Pressure, 12.0f);
            auto high = client.datapoints().write(chain_max);
            check(high.has_value() && high->applied(),
                  "Druckkette nahe Maximum (aufsteigend) applied", describe(high));

            // Verletzte Kette: Firmware muss constraint_violation liefern —
            // und die Client-Vorvalidierung muss dasselbe VOR dem Netz sehen.
            DatapointWriteSet broken;
            broken.set(dp::Fon_Min_Pressure, 3.0f);
            broken.set(dp::Fon_Max_Pressure, 2.0f);
            auto pre = client.datapoints().validate_constraints(broken);
            check(!pre.has_value() &&
                      pre.error().code == ErrorCode::ConstraintViolation &&
                      pre.error().datapoint == "Fon_Max_Pressure",
                  "Client-Vorvalidierung meldet Constraint-Verletzung "
                  "(gleiche Feldnennung wie die Firmware)");

            protocol::RequestSpec spec;
            spec.type = "dp_write";
            spec.body = {{"dp",
                          {{"Fon_Min_Pressure", 3.0}, {"Fon_Max_Pressure", 2.0}}}};
            auto remote = client.raw().request(std::move(spec));
            check(remote && remote->value("status", "") == "rejected" &&
                      (*remote)["errors"].value("Fon_Max_Pressure", "") ==
                          "constraint_violation",
                  "Firmware lehnt Constraint-Verletzung ab "
                  "(Fon_Min >= Fon_Max)");
        }
    }

    // -----------------------------------------------------------------------
    section("8. Negativtests (Firmware-Validierung) + Batch-Atomizitaet");
    // -----------------------------------------------------------------------
    // Die Firmware muss fehlerhafte Schreibversuche mit status "rejected"
    // und dem passenden Grund je Datenpunkt beantworten. Zusaetzlich wird
    // geprueft, dass ein teilweise ungueltiger Batch gar nichts veraendert.
    {
        // dp_write an der typisierten API vorbei senden, damit die Anfrage
        // ungeprueft bei der Firmware ankommt.
        auto raw_write = [&](nlohmann::json dp) {
            protocol::RequestSpec spec;
            spec.type = "dp_write";
            spec.body = {{"dp", std::move(dp)}};
            return client.raw().request(std::move(spec));
        };

        // Vier Ablehnungsgruende: unbekannter Name, Schreiben auf einen
        // ReadOnly-Punkt, String statt Zahl, String ueber der Maximallaenge.
        auto unknown = raw_write({{"Totally_Unknown_DP", 1}});
        check(unknown && unknown->value("status", "") == "rejected" &&
                  (*unknown)["errors"].value("Totally_Unknown_DP", "") ==
                      "unknown_name",
              "unknown_name wird abgelehnt");

        auto read_only = raw_write({{"Fon_Current_Pressure", 1.0}});
        check(read_only && read_only->value("status", "") == "rejected" &&
                  (*read_only)["errors"].value("Fon_Current_Pressure", "") ==
                      "read_only",
              "read_only wird abgelehnt");

        auto type_mismatch = raw_write({{"Fon_Min_Pressure", "hello"}});
        check(type_mismatch && type_mismatch->value("status", "") == "rejected" &&
                  (*type_mismatch)["errors"].value("Fon_Min_Pressure", "") ==
                      "type_mismatch",
              "type_mismatch wird abgelehnt");

        auto too_long = raw_write({{"Network_SSID", std::string(70, 'x')}});
        check(too_long && too_long->value("status", "") == "rejected" &&
                  (*too_long)["errors"].value("Network_SSID", "") == "too_long",
              "too_long (>63 Zeichen) wird abgelehnt");

        // Client-seitige Vorvalidierung (typisierte API faengt frueher):
        auto client_side = client.datapoints().write(dp::Fon_Min_Pressure, 99.0f);
        check(!client_side.has_value() &&
                  client_side.error().code == ErrorCode::OutOfRange,
              "typisierte API validiert VOR dem Netz (OutOfRange)");

        // Atomizitaet: gueltig + ungueltig in einem Batch -> NICHTS wird
        // angewandt.
        const auto label_before = client.datapoints().read(dp::Fon_Event_Label);
        auto atomic = raw_write(
            {{"Fon_Event_Label", 3}, {"Fon_Min_Pressure", 99.0}});
        const auto label_after = client.datapoints().read(dp::Fon_Event_Label);
        check(atomic && atomic->value("status", "") == "rejected" &&
                  label_before && label_after && *label_before == *label_after,
              "Batch ist atomar: gueltiger Teil wird bei Rejection NICHT "
              "angewandt");

        // dp_read mit unbekanntem Namen: KEIN Fehler, kein Abbruch — der
        // lokale Server laesst Unbekanntes still weg (dp_read_into mit
        // unknown_out=NULL, local_protocol.c); die Cloud liefert zusaetzlich
        // eine unknown-Liste. Beide Varianten sind vertragskonform.
        protocol::RequestSpec read_spec;
        read_spec.type = "dp_read";
        read_spec.body = {{"names", {"System_Uptime", "Totally_Unknown_DP"}}};
        auto read_unknown = client.raw().request(std::move(read_spec));
        const bool tolerated =
            read_unknown && (*read_unknown)["dp"].contains("System_Uptime") &&
            !(*read_unknown)["dp"].contains("Totally_Unknown_DP");
        check(tolerated,
              "dp_read toleriert unbekannte Namen (bekannte werden geliefert)");
    }

    // -----------------------------------------------------------------------
    section("9. Staging/Commit (Konfigurationseditor-Workflow)");
    // -----------------------------------------------------------------------
    // Editor-Ablauf: Werte lokal stagen, vor dem Netz validieren (gueltige
    // und absichtlich verletzte Kette), atomar committen und per Read
    // bestaetigen. Nach applied muss das Staging leer sein.
    {
        auto& dps = client.datapoints();

        // Die Grenzwerttests haben die Druckkette bei ~10 bar hinterlassen —
        // ein Teil-Staging (nur Min/Max) wuerde die Cross-Field-Regeln
        // verletzen. Also die KOMPLETTE Kette stagen (realer Editor-Fall).
        (void)dps.stage(dp::Fon_Alert_Low_Pressure, 0.3f);
        (void)dps.stage(dp::Fon_Min_Pressure, 2.1f);
        (void)dps.stage(dp::Fon_Max_Pressure, 3.6f);
        (void)dps.stage(dp::Fon_Alert_High_Pressure, 4.5f);
        check(dps.has_staged_changes() && dps.validate_staged().has_value(),
              "stage() + validate_staged() (inkl. Cross-Field-Regeln)");

        // Gegenprobe: eine kaputte Kette faellt schon in validate_staged().
        (void)dps.stage(dp::Fon_Max_Pressure, 1.0f);   // < Min=2.1
        auto invalid = dps.validate_staged();
        check(!invalid.has_value() &&
                  invalid.error().code == ErrorCode::ConstraintViolation,
              "validate_staged() erkennt Cross-Field-Verletzung vor dem Netz");
        (void)dps.stage(dp::Fon_Max_Pressure, 3.6f);   // reparieren

        auto committed = dps.commit();
        check(committed.has_value() && committed->applied(),
              "commit() schreibt atomar", describe(committed));
        check(!dps.has_staged_changes(), "Staging nach applied geleert");

        auto verify = dps.read(dp::Fon_Min_Pressure);
        check(verify && std::abs(*verify - 2.1f) < 1e-4, "Commit per Read bestaetigt");
        // Kette bleibt konsistent stehen; die Baseline restauriert der Guard.
    }

    // -----------------------------------------------------------------------
    section("10. Commands");
    // -----------------------------------------------------------------------
    // Nur die ungefaehrlichen Kommandos: Off (Relais muss danach aus sein),
    // anschliessend Auto, damit das Geraet nicht abgeschaltet zurueckbleibt.
    // Ein unbekanntes Kommando muss als Ablehnung des Geraets ankommen,
    // nicht als Transportfehler.
    {
        auto off = client.commands().set_state(FountainState::Off);
        check(off.has_value() && off->applied(), "set_state(Off) applied",
              off ? (off->error ? *off->error : "") : off.error().to_string());

        std::this_thread::sleep_for(500ms);
        auto relay = client.datapoints().read(dp::Fon_Relay_Output);
        check(relay.has_value() && *relay == false, "Relay nach Off aus");

        auto autos = client.commands().set_state(FountainState::Auto);
        check(autos.has_value() && autos->applied(),
              "set_state(Auto) applied (Normalzustand wiederhergestellt)");

        auto bogus = client.commands().raw("frobnicate", std::nullopt, std::nullopt);
        check(bogus.has_value() && !bogus->applied() &&
                  bogus->error == "unknown_command",
              "unbekanntes Kommando -> rejected/unknown_command (kein "
              "Transportfehler)");

        skip("reboot / wd_fault / link_fault / turn_on (nur mit expliziter "
             "Freigabe)");
    }

    // -----------------------------------------------------------------------
    section("11. Logs (Pull, Pagination, prev-Boot, flush)");
    // -----------------------------------------------------------------------
    // Nur lesende bzw. harmlose Log-Operationen; Quittieren des Vorboot-Logs
    // und Loeschen des Runtime-Logs werden uebersprungen.
    {
        // Eine Seite (max. 16 Records): Sequenznummern streng steigend,
        // Level hoechstens 5.
        auto batch = client.logs().read({.max_records = 16});
        check(batch.has_value(), "log_read",
              batch ? std::to_string(batch->records.size()) + " records, next_seq=" +
                          std::to_string(batch->next_seq)
                    : batch.error().to_string());
        if (batch) {
            bool ascending = true;
            for (std::size_t i = 1; i < batch->records.size(); i++) {
                if (batch->records[i].sequence <= batch->records[i - 1].sequence) {
                    ascending = false;
                }
            }
            check(ascending, "Log-Sequenzen streng steigend");
            bool levels_ok = true;
            for (const auto& record : batch->records) {
                if (record.level > 5) levels_ok = false;
            }
            check(levels_ok, "Log-Level im gueltigen Bereich (0..5)");
        }

        // Komplettabholung ueber mehrere Seiten: muss gelingen und darf
        // nicht weniger liefern als die einzelne Seite zuvor.
        auto everything = client.logs().read_all();
        check(everything.has_value(), "read_all() paginiert vollstaendig",
              everything ? std::to_string(everything->size()) + " records"
                         : everything.error().to_string());
        if (everything && batch) {
            check(everything->size() >= batch->records.size(),
                  "read_all() liefert mindestens so viel wie eine Seite");
        }

        // Log des vorherigen Boots: das available-Flag der Antwort muss mit
        // dem Datenpunkt Log_Prev_Boot_Available uebereinstimmen.
        auto prev_flag = client.datapoints().read(dp::Log_Prev_Boot_Available);
        auto previous = client.logs().read_previous({.max_records = 8});
        check(previous.has_value(), "log_read_prev");
        if (previous && prev_flag) {
            check(previous->previous_boot_available == *prev_flag,
                  "available-Flag == Log_Prev_Boot_Available",
                  std::string("batch=") +
                      (previous->previous_boot_available ? "true" : "false") +
                      " dp=" + (*prev_flag ? "true" : "false"));
        }
        skip("log ack_previous / clear_runtime (destruktiv)");

        auto flushed = client.logs().flush();   // Log_Command=3: kompatibler No-op
        check(flushed.has_value(), "logs().flush() (Log_Command=3)");
    }

    // -----------------------------------------------------------------------
    section("12. Polling + Subscriptions");
    // -----------------------------------------------------------------------
    // Zwei Poll-Gruppen (500 ms und 2 s) laufen 6,5 s lang. Erwartung:
    // mindestens 6 Requests, im Schnitt mindestens 2 Punkte je Request,
    // kein Poll-Fehler, mindestens ein Change-Callback fuer System_Uptime
    // und der Druck im Cache mit Quelle PeriodicPoll.
    {
        // Zaehlt die Change-Callbacks; atomar, weil sie auf dem IO-Thread
        // der Library laufen.
        std::atomic<int> changes{0};
        auto subscription = client.datapoints().subscribe(
            dp::System_Uptime,
            [&](const DatapointChange<std::uint32_t>&) { changes++; });

        auto& poll = client.polling();
        poll.every(500ms, dp::Fon_Current_Pressure, dp::Fon_Current_State,
                   dp::System_Uptime);
        poll.every(2s, dp::System_RSSI, dp::Fon_Fault_Code);
        poll.start();
        // 6,5 s: System_Uptime wird firmwareseitig nur im 5-s-Monitorzyklus
        // aktualisiert (main_monitor_cycle) — so ist >=1 Update garantiert.
        std::this_thread::sleep_for(6500ms);
        poll.stop();

        const auto stats = poll.stats();
        std::printf("        requests=%llu coalesced=%llu skipped=%llu "
                    "missed=%llu failures=%llu\n",
                    (unsigned long long)stats.requests,
                    (unsigned long long)stats.coalesced_points,
                    (unsigned long long)stats.skipped_inflight,
                    (unsigned long long)stats.missed_deadlines,
                    (unsigned long long)stats.failures);
        check(stats.requests >= 6, "Poller hat gebuendelte Requests gesendet");
        check(stats.coalesced_points >= 2 * stats.requests,
              "Coalescing: mehrere Punkte je Request");
        check(stats.failures == 0, "keine Poll-Fehler");
        // Der 5-s-Monitorzyklus garantiert mindestens ein Uptime-Update im
        // 6,5-s-Fenster; das Polling (500 ms) traegt es in den Cache.
        check(changes.load() >= 1, "Uptime-Subscription feuerte",
              std::to_string(changes.load()) + " Changes in 6.5 s");

        auto cached_pressure = client.datapoints().cached(dp::Fon_Current_Pressure);
        check(cached_pressure &&
                  cached_pressure->source == DatapointSource::PeriodicPoll,
              "Cache-Quelle = PeriodicPoll");
    }

    // -----------------------------------------------------------------------
    section("13. Request-Timeout als typisierter Fehler");
    // -----------------------------------------------------------------------
    // Ein abgelaufener Request muss als ErrorCode::RequestTimeout in der
    // Domaene Timeout zurueckkommen — nicht als leere Antwort. Es werden nur
    // dp_read-Requests gesendet, am Geraet aendert sich nichts.
    {
        // Deterministisch: erst max_in_flight (4) fuellen, dann einen Request
        // mit 1-ms-Deadline einreihen — er laeuft in der WARTESCHLANGE ab,
        // unabhaengig davon, wie schnell das Geraet antwortet.
        for (int i = 0; i < 4; i++) {
            protocol::RequestSpec filler;
            filler.type = "dp_read";
            filler.body = {{"names", {"System_Uptime"}}};
            client.raw().async_request(std::move(filler), [](auto) {});
        }
        protocol::RequestSpec spec;
        spec.type = "dp_read";
        spec.body = {{"names", {"System_Uptime"}}};
        spec.timeout = 1ms;
        auto response = client.raw().request(std::move(spec));
        check(!response.has_value() &&
                  response.error().code == ErrorCode::RequestTimeout &&
                  response.error().domain == ErrorDomain::Timeout,
              "1-ms-Deadline -> ErrorCode::RequestTimeout (kein null-JSON)",
              response.has_value() ? "Antwort kam durch"
                                   : response.error().to_string());
    }

    // -----------------------------------------------------------------------
    section("14. Baseline restaurieren + finaler Abgleich");
    // -----------------------------------------------------------------------
    // Alle in Abschnitt 5 gesicherten Werte in einem atomaren Batch
    // zurueckschreiben und danach frisch vom Geraet lesen. Erwartung: jeder
    // Punkt hat wieder exakt seinen Ausgangswert; jede Abweichung wird
    // namentlich gemeldet und macht den Abschnitt zum FAIL.
    {
        auto restored = guard->restore();
        check(restored.has_value() && restored->applied(),
              "Baseline atomar restauriert", describe(restored));

        // Finaler Read gegen die Baseline.
        std::vector<std::string> names;
        for (const auto& [name, value] : guard->baseline().values()) {
            (void)value;
            names.push_back(name);
        }
        auto final_state = client.datapoints().read_names(names);
        std::size_t diffs = 0;
        if (final_state) {
            for (const auto& [name, value] : guard->baseline().values()) {
                const DatapointValue* now = final_state->find(name);
                if (now == nullptr || *now != value) {
                    diffs++;
                    warn("Baseline-Abweichung nach Restore", name);
                }
            }
        }
        check(final_state.has_value() && diffs == 0,
              "finaler Readback == Baseline (" +
                  std::to_string(guard->baseline().size()) + " Punkte)");
    }

    // Dispatcher-Zaehler des gesamten Laufs, nur zur Information.
    const auto metrics = client.metrics();
    std::printf("\nDispatcher: sent=%llu completed=%llu timeouts=%llu "
                "unexpected=%llu deferrals=%llu\n",
                (unsigned long long)metrics.sent,
                (unsigned long long)metrics.completed,
                (unsigned long long)metrics.timeouts,
                (unsigned long long)metrics.unexpected_responses,
                (unsigned long long)metrics.rate_limit_deferrals);

    // Sauberes Trennen: disconnect() muss gelingen und der Client danach im
    // Zustand Disconnected stehen.
    auto disconnected = client.disconnect();
    check(disconnected.has_value() && client.state() == ClientState::Disconnected,
          "disconnect() wartet bis Disconnected");

    // Gesamtergebnis; der Exit-Code haengt allein an der Zahl der FAILs.
    std::printf("\n==================== ERGEBNIS ====================\n");
    std::printf("PASS: %d   FAIL: %d   WARN: %d   SKIP: %d\n", g_score.pass,
                g_score.fail, g_score.warn, g_score.skip);
    return g_score.fail == 0 ? 0 : 1;
}
