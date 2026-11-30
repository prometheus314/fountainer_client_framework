// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// device_example.cpp — kommentiertes Lehrbeispiel fuer die fountainer-API.
//
// Zeigt in EINER Klasse (DeviceExample) den kompletten Umgang mit einem
// Geraet:
//
//   1.  Verbinden (Builder, mTLS + HMAC, connect == Fountain RUNNING)
//   2.  Geraeteinformationen (ConnectionInfo)
//   3.  Datenpunkte lesen — typisiert, mehrere auf einmal, dynamisch
//   4.  ALLE Datenpunkte (kDatapointCount) inkl. Katalog-Metadaten ausgeben
//   5.  Cache: cached() liest NIE das Netz
//   6.  Subscriptions: typisierte Change-Callbacks (RAII-Token)
//   7.  Polling: ein Scheduler buendelt zyklische Reads
//   8.  Schreiben: einzeln, als atomarer Batch, mit Baseline-Restore
//   9.  Staging/Commit: der Konfigurationseditor-Workflow
//   10. Cross-Field-Constraints VOR dem Netz pruefen
//   11. Kommandos (set_state, turn_on, ...)
//   12. Logs lesen (inkl. Pagination)
//   13. Geraete-Events (Alerts, Heartbeat, Verbindungszustand)
//   14. Raw-Protokoll als Escape-Hatch + Metriken
//   15. Sauber trennen
//
// Bauen/Starten (Docker, Config wie CLI/Hardware-Test):
//   docker compose run --rm client build
//   docker compose run --rm --entrypoint "" client
//       /app/build/example_class /app/config/<geraet>.json
//
// Alle Schreibzugriffe sind SICHER gewaehlt (DatapointRestoreGuard stellt
// die Ausgangswerte wieder her); destruktive Kommandos (reboot, wd_fault)
// werden nur gezeigt, nicht ausgefuehrt.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fountainer/client.hpp>                     // High-Level-Fassade
#include <fountainer/config.hpp>                     // JSON-Config (optional)
#include <fountainer/datapoints/constraints.hpp>     // Cross-Field-Regeln
#include <fountainer/datapoints/generated.hpp>       // dp::... (typisierte Konstanten)
#include <fountainer/datapoints/restore_guard.hpp>   // Baseline-Restore
#include <fountainer/logging/logger.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

// ===========================================================================
// DeviceExample — kapselt eine Geraeteverbindung und fuehrt die API vor.
//
// In einer echten Anwendung wuerde man den Client als Member genau so
// halten: EIN Client pro Geraet, langlebig, Reconnect macht die Library.
// ===========================================================================
class DeviceExample {
public:
    // 1. VERBINDEN
    //
    // Der Builder sammelt die Konfiguration und validiert sie beim build()
    // (fehlende/unlesbare Zertifikatsdateien fallen HIER auf, nicht erst
    // beim connect). Rueckgabe ist Result<Client> — Fehler sind Werte,
    // keine Exceptions.
    static Result<DeviceExample> create(const Config& config)
    {
        // HMAC-Schluessel (64 Hex-Zeichen) aus der Datei laden. Der Pfad
        // steht in der Config — der Schluessel selbst landet NIE in Logs.
        auto hmac = HmacCredentials::from_file(config.fountain.kid,
                                               config.fountain.hmac_key_file);
        if (!hmac) return fail(hmac.error());

        auto built =
            Client::builder(Endpoint{config.device.host, config.device.port,
                                     config.device.path,
                                     config.device.subprotocol})
                // mTLS: private CA + eigenes Client-Zertifikat. Das Geraet
                // hat eine DHCP-IP ohne DNS-Namen, deshalb wird EXPLIZIT nur
                // die Zertifikatskette geprueft (kein stilles "unsicher").
                .with_tls(TlsCredentials::mutual_tls(
                    config.tls.ca_file, config.tls.client_cert_file,
                    config.tls.client_key_file,
                    EndpointIdentityPolicy::VerifyCertificateChainOnly))
                // Fountain-HMAC: authentisiert Control-Nachrichten INNERHALB
                // der Session (zweite Sicherheitsebene neben TLS).
                .with_hmac(std::move(*hmac))
                // Nur dieses Geraet akzeptieren — ein fremdes hello wird
                // mit 4004 abgelehnt.
                .with_expected_device(config.fountain.device_id)
                // Reconnect uebernimmt die Library (Backoff 1..60 s,
                // Auth-Fehler bekommen bewusst 300 s Abstand).
                .with_reconnect({.enabled = true,
                                 .initial_delay = 1s,
                                 .max_delay = 60s})
                .build();
        if (!built) return fail(built.error());
        return DeviceExample(std::move(*built));
    }

    // Fuehrt alle Beispielabschnitte nacheinander aus. Exit-Code 1, wenn
    // die Verbindung nicht zustande kommt, sonst 0 — Fehler einzelner
    // Abschnitte werden nur ausgegeben.
    int run()
    {
        if (!connect()) return 1;
        show_connection_info();
        read_single_and_multi();
        read_dynamic();
        list_all_datapoints();
        cache_example();
        subscription_and_polling_example();
        write_examples();
        staging_commit_example();
        command_examples();
        log_examples();
        raw_and_metrics_example();
        disconnect();
        return 0;
    }

private:
    // Uebernimmt den fertig gebauten Client und meldet die Event-Callbacks
    // an; privat, weil Instanzen nur ueber create() entstehen.
    explicit DeviceExample(Client client) : client_(std::move(client))
    {
        subscribe_events();
    }

    // 13. GERAETE-EVENTS — am besten VOR dem connect registrieren.
    //
    // Spontane Nachrichten des Geraets sind Domaenenobjekte, keine
    // Logzeilen. Die Subscription-Tokens sind RAII: Destruktor = Abmelden.
    // Callbacks laufen auf dem IO-Thread der Library -> kurz halten und
    // KEINE blockierenden API-Aufrufe darin machen (dafuer gibt es die
    // async_*-Varianten).
    void subscribe_events()
    {
        event_subscriptions_.push_back(client_.events().on_connection_state(
            [](const ConnectionStateChange& change) {
                std::cout << "[event] Zustand: " << to_string(change.previous)
                          << " -> " << to_string(change.current);
                if (change.cause) std::cout << " (" << change.cause->to_string() << ")";
                std::cout << '\n';
            }));

        event_subscriptions_.push_back(client_.events().on_device_alert(
            [](const DeviceAlert& alert) {
                // Z. B. Druckalarm: code="PRESSURE_HIGH", datapoint, value...
                std::cout << "[event] ALARM " << alert.code << ": " << alert.detail
                          << '\n';
            }));

        event_subscriptions_.push_back(client_.events().on_heartbeat(
            [](const Heartbeat& heartbeat) {
                // Lokal deaktiviert (Firmware sendet keinen Heartbeat),
                // im Backend-Betrieb kommt er zyklisch.
                std::cout << "[event] Heartbeat, uptime=" << heartbeat.uptime_s
                          << " s\n";
            }));

        event_subscriptions_.push_back(client_.events().on_protocol_warning(
            [](const ProtocolWarning& warning) {
                // Nicht-fatale Auffaelligkeiten (verworfene Frames, ...).
                std::cout << "[event] Protokollhinweis: " << warning.reason << '\n';
            }));
    }

    // Baut die Verbindung auf und merkt sich die ConnectionInfo. false bei
    // einem Verbindungsfehler — run() bricht dann mit Exit-Code 1 ab.
    bool connect()
    {
        std::cout << "\n=== 1. Verbinden ===\n";

        // connect() ist erst erfolgreich, wenn die FOUNTAIN-SESSION laeuft
        // (hello -> hello_ack -> signierter Proof -> RUNNING). Ein blosser
        // TCP/TLS/WebSocket-Erfolg reicht nicht — vorher wuerde das Geraet
        // alle Control-Nachrichten ignorieren.
        auto info = client_.connect();
        if (!info) {
            // Fehler sind typisiert: domain (tls/timeout/auth/...) + code.
            std::cerr << "Verbindung fehlgeschlagen: " << info.error().to_string()
                      << '\n';
            return false;
        }
        info_ = *info;
        return true;
    }

    // Gibt die beim connect() gemerkten Geraetedaten aus (kein Request).
    void show_connection_info()
    {
        std::cout << "\n=== 2. Geraeteinformationen (aus dem Handshake) ===\n";
        // ConnectionInfo stammt aus dem hello des Geraets plus dem Ergebnis
        // der Authentisierungsverhandlung.
        std::cout << "  device_id : " << info_.device_id << '\n'
                  << "  serial    : " << info_.serial << '\n'
                  << "  firmware  : " << info_.firmware_version << '\n'
                  << "  hardware  : " << info_.hardware_revision << '\n'
                  << "  boot      : " << info_.boot_reason << '\n'
                  << "  protokoll : v" << int(info_.protocol_version) << '\n'
                  << "  auth      : " << info_.auth_scheme
                  << " (kid=" << info_.auth_kid << ")\n";
    }

    // Liest einen Einzelwert und danach vier Werte in einem Request, jeweils
    // ueber die generierten dp::-Konstanten mit festem C++-Typ.
    void read_single_and_multi()
    {
        std::cout << "\n=== 3. Typisiert lesen ===\n";

        // EINZELWERT: dp::Fon_Current_Pressure ist eine GENERIERTE Konstante
        // aus der Firmware-Quelle dp_list.def. Der Rueckgabetyp ist
        // Result<float> — der C++-Typ steckt im Datenpunkt, kein JSON.
        auto pressure = client_.datapoints().read(dp::Fon_Current_Pressure);
        if (pressure) {
            std::cout << "  Druck: " << *pressure << " bar\n";
        } else {
            std::cout << "  Druck-Read fehlgeschlagen: "
                      << pressure.error().to_string() << '\n';
        }

        // MEHRERE WERTE IN EINEM REQUEST: die Namen wandern gebuendelt in
        // ein einziges dp_read (wichtig wegen des Rate-Limits der Firmware).
        auto snapshot = client_.datapoints().read(
            dp::Fon_Current_State, dp::Fon_Relay_Output, dp::System_Uptime,
            dp::System_RSSI);
        if (snapshot) {
            // Typisierter Zugriff auf den Snapshot:
            auto state = snapshot->get(dp::Fon_Current_State);    // uint8_t
            auto relay = snapshot->get(dp::Fon_Relay_Output);     // bool
            auto uptime = snapshot->get(dp::System_Uptime);       // uint32_t
            auto rssi = snapshot->get(dp::System_RSSI);           // int8_t
            if (state && relay && uptime && rssi) {
                std::cout << "  Zustand=" << int(*state)
                          << " Relais=" << (*relay ? "AN" : "aus")
                          << " Uptime=" << *uptime << " s"
                          << " RSSI=" << int(*rssi) << " dBm\n";
            }
        }

        // COMPILE-TIME-SCHUTZ: das hier wuerde NICHT kompilieren, weil
        // Device_SW_Version ReadOnly ist (WritableDatapoint-Concept):
        //   client_.datapoints().write(dp::Device_SW_Version, "fake");
    }

    // Liest ueber einen Namen als String (Laufzeit-API) und zeigt, dass ein
    // unbekannter Name als Fehlercode zurueckkommt.
    void read_dynamic()
    {
        std::cout << "\n=== 3b. Dynamisch lesen (Laufzeitname) ===\n";

        // Fuer Tools/GUIs, die Namen erst zur Laufzeit kennen: Rueckgabe ist
        // ein DatapointValue (std::variant ueber alle Wire-Typen).
        auto value = client_.datapoints().read("Ambient_Temperature");
        if (value) {
            const auto* descriptor = catalog::find("Ambient_Temperature");
            // to_display_string nutzt die Katalog-Metadaten (Einheit,
            // Dezimalstellen) aus den dp_list.def-Annotationen.
            std::cout << "  Ambient_Temperature = "
                      << to_display_string(*descriptor, *value) << '\n';
        }

        // Unbekannte Namen sind ein sauberer Fehler, kein Absturz:
        auto unknown = client_.datapoints().read("Gibt_Es_Nicht");
        std::cout << "  Unbekannter Name -> "
                  << (unknown ? "?" : std::string(to_string(unknown.error().code)))
                  << '\n';
    }

    // Eine Zeile der Datenpunkttabelle mit festen Spaltenbreiten.
    static void print_table_row(std::string_view name, std::string_view type,
                                std::string_view access,
                                std::string_view persistence,
                                std::string_view range, std::string_view value)
    {
        std::cout << "  " << std::left << std::setw(26) << name << ' '
                  << std::setw(4) << type << ' ' << std::setw(2) << access << ' '
                  << std::setw(8) << persistence << ' ' << std::setw(12) << range
                  << ' ' << value << '\n';
    }

    // Gibt eine Tabelle aller Katalogpunkte mit Typ, Zugriff, Persistenz,
    // Wertebereich und aktuellem Geraetewert aus; sensible Strings bleiben
    // verdeckt, nicht gelieferte Punkte erscheinen als "(fehlt)".
    void list_all_datapoints()
    {
        std::cout << "\n=== 4. ALLE Datenpunkte (Katalog + Live-Werte) ===\n";

        // read_all() holt IMMER alle Namen explizit — der lokale Server
        // wuerde bei einer leeren Liste nur die VOLATILE-Punkte liefern
        // (Firmware-Eigenheit, von der API wegkapsuliert).
        auto all = client_.datapoints().read_all();
        if (!all) {
            std::cout << "  read_all fehlgeschlagen: " << all.error().to_string()
                      << '\n';
            return;
        }

        // Der GENERIERTE Katalog (catalog::all()) liefert zu jedem Punkt
        // Typ, Zugriff, Persistenz, Wertebereich und UI-Metadaten — die
        // eine Quelle der Wahrheit ist dp_list.def der Firmware.
        print_table_row("Name", "Typ", "RW", "Persist", "Bereich", "Wert");
        for (const auto& descriptor : catalog::all()) {
            const DatapointValue* value = all->find(descriptor.name);

            char range[32] = "-";
            if (descriptor.numeric() && !std::isnan(descriptor.min)) {
                std::snprintf(range, sizeof range, "%g..%g", descriptor.min,
                              descriptor.max);
            }

            // SENSIBLE Werte (Passwoerter) nicht ausgeben. Der Katalog
            // markiert sie mit PollClass::Disabled — dieselbe Policy, die
            // auch verhindert, dass der Poller sie automatisch abruft.
            std::string display = "(fehlt)";
            if (value != nullptr) {
                const bool sensitive = descriptor.poll_class == PollClass::Disabled &&
                                       descriptor.type == DatapointType::Str;
                display = sensitive ? "••• (sensibel, nicht angezeigt)"
                                    : to_display_string(descriptor, *value);
            }

            print_table_row(descriptor.name, to_string(descriptor.type),
                            to_string(descriptor.access),
                            to_string(descriptor.persistence), range, display);
        }
        std::cout << "  -> " << all->size() << " von " << kDatapointCount
                  << " Datenpunkten gelesen\n";
    }

    // Zeigt den Druck aus dem lokalen Cache samt Quelle und Qualitaet — der
    // Wert stammt aus den Reads der vorherigen Abschnitte.
    void cache_example()
    {
        std::cout << "\n=== 5. Cache (nie Netzwerk) ===\n";

        // BEGRIFFSDISZIPLIN der API:  read() = Netzwerk,  cached() = NUR der
        // lokale Cache (gefuellt durch Reads, Polling, Push-Reports und
        // Write-Readbacks). cached() ist immer sofort und kann nie scheitern
        // — hoechstens "noch kein Wert vorhanden".
        if (auto cached = client_.datapoints().cached(dp::Fon_Current_Pressure)) {
            std::cout << "  Druck aus dem Cache: " << cached->value << " bar"
                      << "  (Quelle: " << to_string(cached->source)
                      << ", Qualitaet: " << to_string(cached->quality) << ")\n";
            // quality wird bei Verbindungsverlust automatisch "stale" —
            // eine GUI kann den letzten Wert weiter anzeigen UND als
            // veraltet kennzeichnen.
        }
    }

    // Meldet zwei Change-Callbacks an, laesst den Poller 6 s laufen und gibt
    // danach die Poll-Statistik aus. Blockiert fuer diese 6 s.
    void subscription_and_polling_example()
    {
        std::cout << "\n=== 6./7. Subscriptions + Polling (6 s) ===\n";

        // SUBSCRIPTION: typisierter Callback bei WERTAENDERUNG im Cache.
        // Das Token ist RAII — faellt es aus dem Scope, ist man abgemeldet.
        auto pressure_subscription = client_.datapoints().subscribe(
            dp::Fon_Current_Pressure, [](const DatapointChange<float>& change) {
                std::cout << "  [change] Druck: ";
                if (change.old_value) std::cout << *change.old_value << " -> ";
                std::cout << change.value << " bar\n";
            });

        auto uptime_subscription = client_.datapoints().subscribe(
            dp::System_Uptime, [](const DatapointChange<std::uint32_t>& change) {
                std::cout << "  [change] Uptime: " << change.value << " s ("
                          << to_string(change.source) << ")\n";
            });

        // POLLING: EIN Scheduler fuer alle zyklischen Reads. Faellige Punkte
        // werden pro Zyklus zu wenigen dp_read-Requests GEBUENDELT und mit
        // niedriger Prioritaet gesendet — Benutzeraktionen (Writes,
        // Kommandos) ueberholen die Polling-Queue immer.
        auto& poll = client_.polling();
        poll.every(500ms, dp::Fon_Current_Pressure, dp::Fon_Current_State);
        poll.every(5s, dp::System_Uptime, dp::System_RSSI);
        poll.once(dp::Device_Serial_Number);   // einmal pro Verbindung
        // Alternativ: poll.start_defaults() aktiviert die im Katalog
        // hinterlegten Poll-Klassen (Realtime 1 s / Status 5 s / Config 60 s).
        poll.start();

        std::this_thread::sleep_for(6s);
        poll.stop();

        const auto stats = poll.stats();
        std::cout << "  Poll-Statistik: " << stats.requests << " Requests, "
                  << stats.coalesced_points << " gebuendelte Punkte, "
                  << stats.skipped_inflight << " uebersprungen (in-flight)\n";
        // Die Subscriptions enden hier automatisch (RAII).
    }

    // Schreibt drei unkritische Punkte (einzeln und als Batch), zeigt einen
    // clientseitig abgefangenen ungueltigen Wert und stellt am Ende die
    // vorher gesicherten Ausgangswerte wieder her.
    void write_examples()
    {
        std::cout << "\n=== 8. Schreiben (mit Baseline-Restore) ===\n";

        // BASELINE SICHERN: der RestoreGuard liest die aktuellen Werte und
        // stellt sie beim Verlassen des Scopes wieder her — auch wenn
        // zwischendurch etwas schiefgeht. Fuer Tests/Wartung Pflicht.
        auto guard = DatapointRestoreGuard::capture(
            client_.datapoints(),
            {"Fon_Event_Label", "Fon_Report_Interval", "Fon_Min_On_Time"});
        if (!guard) {
            std::cout << "  Baseline fehlgeschlagen: " << guard.error().to_string()
                      << '\n';
            return;
        }

        // EINZELNER TYPISIERTER WRITE: Wertebereich (hier 0..7) wird schon
        // CLIENTSEITIG geprueft; die Firmware validiert trotzdem nochmal
        // (sie bleibt autoritativ) und liefert ein READBACK zurueck, das
        // automatisch in den Cache uebernommen wird.
        auto write = client_.datapoints().write(dp::Fon_Event_Label,
                                                std::uint8_t{5});
        if (!write) {
            // TRANSPORT-Fehler (Timeout, Verbindung weg, ...).
            std::cout << "  Write-Fehler: " << write.error().to_string() << '\n';
        } else if (!write->applied()) {
            // REMOTE-REJECTION: Transport ok, das GERAET hat abgelehnt.
            // Das ist ein normales Ergebnis, KEIN Fehlerpfad!
            for (const auto& error : write->errors) {
                std::cout << "  abgelehnt: " << error.datapoint << " ("
                          << error.reason << ")\n";
            }
        } else if (const auto* echoed = write->readback.find("Fon_Event_Label")) {
            std::cout << "  Fon_Event_Label=5 geschrieben, Readback: "
                      << to_display_string(catalog::at(dp::Fon_Event_Label),
                                           *echoed)
                      << '\n';
        }

        // ATOMARER BATCH: entweder werden ALLE Punkte uebernommen oder
        // keiner (dp_write_batch-Semantik der Firmware).
        DatapointWriteSet batch;
        batch.set(dp::Fon_Report_Interval, std::uint16_t{15});
        batch.set(dp::Fon_Min_On_Time, std::uint16_t{25});
        if (auto batch_result = client_.datapoints().write(batch);
            batch_result && batch_result->applied()) {
            std::cout << "  Batch (2 Punkte) atomar geschrieben\n";
            if (batch_result->warning) {
                // Z. B. "nvs_save_failed": Wert ist im RAM aktiv, aber NICHT
                // dauerhaft gespeichert — fuer Konfig-Tools wichtig!
                std::cout << "  WARNUNG vom Geraet: " << *batch_result->warning
                          << '\n';
            }
        }

        // ABSICHTLICH UNGUELTIG: out-of-range wird VOR dem Netzwerk
        // abgefangen (schnelles Feedback fuer UIs).
        auto invalid = client_.datapoints().write(dp::Fon_Event_Label,
                                                  std::uint8_t{99});
        std::cout << "  Write 99 (max 7) -> "
                  << (invalid ? "?!" : std::string(to_string(invalid.error().code)))
                  << " (clientseitig geblockt)\n";

        // BASELINE ZURUECK: explizit mit Ergebniskontrolle (der Destruktor
        // wuerde es sonst best-effort tun).
        if (auto restored = guard->restore(); restored && restored->applied()) {
            std::cout << "  Baseline wiederhergestellt\n";
        }
    }

    // Stagt die vier Punkte der Druckkette, validiert sie lokal, zeigt eine
    // erkannte Regelverletzung und committet. Die Ausgangswerte der Kette
    // werden vorher gesichert und am Ende zurueckgeschrieben.
    void staging_commit_example()
    {
        std::cout << "\n=== 9./10. Staging/Commit + Cross-Field-Constraints ===\n";

        auto& dps = client_.datapoints();

        // Der EDITOR-WORKFLOW: UI-Eingaben werden lokal GESTAGED (kein
        // Netzwerkverkehr), gemeinsam validiert und dann ATOMAR committed.
        auto guard = DatapointRestoreGuard::capture(
            dps, {"Fon_Alert_Low_Pressure", "Fon_Min_Pressure",
                  "Fon_Max_Pressure", "Fon_Alert_High_Pressure"});
        if (!guard) return;

        // Die Druckkette ist cross-field-gekoppelt:
        //   AlertLow < Min < Max < AlertHigh   (Firmware: dp_constraints_ok)
        (void)dps.stage(dp::Fon_Alert_Low_Pressure, 0.3f);
        (void)dps.stage(dp::Fon_Min_Pressure, 2.0f);
        (void)dps.stage(dp::Fon_Max_Pressure, 3.5f);
        (void)dps.stage(dp::Fon_Alert_High_Pressure, 4.5f);

        // validate_staged() prueft Einzelgrenzen UND die Cross-Field-Regeln
        // (fehlende Operanden kommen aus dem Cache) — dieselben Regeln, die
        // die Firmware anwendet, nur schon VOR dem Netzwerk:
        if (auto valid = dps.validate_staged(); !valid) {
            std::cout << "  Validierung: " << valid.error().to_string() << '\n';
            dps.discard_staged();
            return;
        }
        std::cout << "  Staged-Werte validiert (inkl. Kettenregeln)\n";

        // Beispiel fuer eine ERKANNTE Verletzung, ohne das Geraet zu fragen:
        DatapointWriteSet broken;
        broken.set(dp::Fon_Min_Pressure, 3.0f);
        broken.set(dp::Fon_Max_Pressure, 2.0f);   // Max < Min!
        auto violation = dps.validate_constraints(broken);
        std::cout << "  Kaputte Kette -> "
                  << (violation ? "?!" : violation.error().message) << '\n';

        // COMMIT: alle gestagten Werte in EINEM atomaren dp_write.
        if (auto committed = dps.commit(); committed && committed->applied()) {
            std::cout << "  Commit angewandt (bei 'rejected' bliebe das "
                         "Staging fuer Korrekturen erhalten)\n";
        }

        (void)guard->restore();   // Ausgangswerte zurueck
    }

    // Sendet als einziges Kommando set_state(Auto) und unterscheidet dabei
    // Transportfehler, applied und Ablehnung; alles Weitere steht nur als
    // Kommentar da.
    void command_examples()
    {
        std::cout << "\n=== 11. Kommandos ===\n";

        // Kommandos sind TYPISIERT — keine Wire-Strings im Anwendungscode.
        // set_state(Off) laeuft intern mit hoechster Prioritaet
        // (SafetyControl): ein Not-Aus steht nie hinter der Polling-Queue.
        auto result = client_.commands().set_state(FountainState::Auto);
        if (!result) {
            std::cout << "  Transportfehler: " << result.error().to_string() << '\n';
        } else if (result->applied()) {
            std::cout << "  set_state(Auto) -> applied\n";
        } else {
            // Ablehnung durch die GERAETELOGIK (z. B. gelatchter Fault) —
            // wieder: normales Ergebnis, kein Transportfehler.
            std::cout << "  set_state(Auto) -> rejected ("
                      << result->error.value_or("?") << ")\n";
        }

        // Weitere Kommandos (hier nur gezeigt, nicht ausgefuehrt):
        //   client_.commands().set_state(FountainState::Off);   // Not-Aus
        //   client_.commands().turn_on_for(90s);   // rundet auf 30-s-Schritte
        //   client_.commands().restart_pump();
        //   client_.commands().reboot();           // Geraeteneustart!
        //
        // Diagnose (bewusst versteckt hinter maintenance() UND einem
        // Options-Schalter, Konzept §15.2):
        //   client_.options().enable_test_commands = true;
        //   client_.maintenance().diagnostics().force_poor_link(60s);
        //   client_.maintenance().diagnostics().inject_watchdog_fault(5s);
    }

    // Liest eine gefilterte Log-Seite, das komplette Runtime-Log und das Log
    // des vorherigen Boots — ausschliesslich lesend, nichts wird quittiert
    // oder geloescht.
    void log_examples()
    {
        std::cout << "\n=== 12. Geraete-Logs ===\n";

        // EINE Seite mit Filter: seit Sequenz X, Mindest-Level, max. Anzahl.
        auto batch = client_.logs().read({.since_sequence = 0,
                                          .minimum_level = LogLevel::Info,
                                          .max_records = 5});
        if (batch) {
            std::cout << "  boot_id=" << batch->boot_id
                      << " next_seq=" << batch->next_seq << '\n';
            for (const auto& record : batch->records) {
                std::cout << "    #" << record.sequence << " [lvl "
                          << int(record.level) << "] " << record.text << '\n';
            }
        }

        // KOMPLETTES Runtime-Log: read_all() paginiert selbststaendig und
        // setzt dabei beim LETZTEN EMPFANGENEN Record fort (das Byte-Budget
        // der Firmware kann Batches kuerzen — next_seq allein reicht nicht).
        if (auto everything = client_.logs().read_all()) {
            std::cout << "  read_all(): " << everything->size()
                      << " Records insgesamt\n";
        }

        // Logs des VORHERIGEN Boots (z. B. nach einem Absturz):
        if (auto previous = client_.logs().read_previous({.max_records = 3})) {
            std::cout << "  Vorheriger Boot verfuegbar: "
                      << (previous->previous_boot_available ? "ja" : "nein")
                      << '\n';
            // Quittieren erst, wenn die Daten gesichert sind (DESTRUKTIV):
            //   client_.logs().ack_previous(previous->boot_id);
        }

        // Weitere Operationen: flush() (Log_Command=3, harmlos) und
        // clear_runtime() (Log_Command=1, DESTRUKTIV — loescht das Log).
    }

    // Sendet einen rohen dp_read mit eigener Deadline und gibt danach die
    // Zaehler des Dispatchers aus.
    void raw_and_metrics_example()
    {
        std::cout << "\n=== 14. Raw-Protokoll + Metriken ===\n";

        // ESCAPE-HATCH fuer Werkzeuge/Diagnose: rohe Requests mit eigener
        // Deadline. Fuer normale Anwendungen NICHT der richtige Weg — dafuer
        // gibt es die typisierten Services oben.
        protocol::RequestSpec spec;
        spec.type = "dp_read";
        spec.body = {{"names", {"System_Memory_Free"}}};
        spec.timeout = 5000ms;
        if (auto response = client_.raw().request(std::move(spec))) {
            std::cout << "  raw dp_read -> "
                      << (*response)["dp"]["System_Memory_Free"] << " B frei\n";
        }

        // Dispatcher-Metriken fuer Observability/Debugging:
        const auto metrics = client_.metrics();
        std::cout << "  Metriken: gesendet=" << metrics.sent
                  << " beantwortet=" << metrics.completed
                  << " Timeouts=" << metrics.timeouts
                  << " Rate-Limit-Wartezeiten=" << metrics.rate_limit_deferrals
                  << '\n';
    }

    // Schliesst die Verbindung und gibt den Endzustand des Clients aus.
    void disconnect()
    {
        std::cout << "\n=== 15. Trennen ===\n";
        // disconnect() kehrt erst zurueck, wenn die Verbindung WIRKLICH zu
        // ist (Close-Handshake abgeschlossen). Offene Requests scheitern
        // typisiert mit ErrorCode::Disconnected — nie mit null-Daten.
        (void)client_.disconnect();
        std::cout << "  getrennt, Zustand: " << to_string(client_.state()) << '\n';
    }

    // Der eine, langlebige Client dieser Geraeteverbindung.
    Client client_;
    // Geraetedaten aus dem Handshake; gueltig nach erfolgreichem connect().
    ConnectionInfo info_{};
    // Haelt die Event-Abos am Leben — sie enden mit dem Objekt.
    std::vector<Subscription> event_subscriptions_;
};

// ===========================================================================
// main — Konfiguration laden und das Beispiel ausfuehren.
// Exit-Code: 0 = Durchlauf beendet, 1 = Config, Setup oder Verbindung
// fehlgeschlagen, 2 = falscher Aufruf.
// ===========================================================================
int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <config.json>\n"
                  << "  z. B. /app/config/<geraet>.json\n";
        return 2;
    }

    // Die JSON-Config buendelt Endpoint + Zertifikatspfade + Geraeteidentitaet.
    // Eine Anwendung kann all das genauso gut direkt im Code setzen (siehe
    // DeviceExample::create) — die Datei ist nur Bequemlichkeit.
    Config config;
    try {
        config = load_config(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "config: " << e.what() << '\n';
        return 1;
    }
    log::set_level(log::Level::Warn);   // Beispielausgabe soll dominieren

    auto example = DeviceExample::create(config);
    if (!example) {
        std::cerr << "Setup fehlgeschlagen: " << example.error().to_string() << '\n';
        return 1;
    }
    return example->run();
}
