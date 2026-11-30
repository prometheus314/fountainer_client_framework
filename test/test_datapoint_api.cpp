// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Datenpunkt-API jenseits der typisierten Standardwege: Deskriptor-Helfer,
// DatapointSnapshot, DatapointWriteSet, dynamische Manager-Methoden (read/write per Name, cached_raw/cached_snapshot,
// stage per Name, validate_constraints, subscribe_raw) und Poller-Steuerung
// (pause/resume/disable/set_class_interval/next_deadline/every per Name).
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <set>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/datapoints/poller.hpp>
#include <fountainer/datapoints/write_set.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Manager mit synchronem Fake-Submit: Antworten kommen aus `device`.
// dp_read liefert nur die in `device` vorhandenen Namen, dp_write uebernimmt
// die Werte nach `device` und antwortet "applied" mit Readback. Mit
// auto_answer=false bleibt die Antwort aus und der Handler wird in `handlers`
// geparkt (Request bleibt "in flight"). `requests` protokolliert alles, was
// ins "Netz" ging.
struct Harness {
    DatapointManager manager;
    std::vector<protocol::RequestSpec> requests;
    std::vector<protocol::ResponseHandler> handlers;
    bool auto_answer = true;
    json device = json::object();

    Harness()
    {
        manager.bind(
            [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
                requests.push_back(spec);
                if (!auto_answer) {
                    handlers.push_back(std::move(handler));
                    return;
                }
                if (spec.type == "dp_read") {
                    json dp = json::object();
                    for (const auto& n : spec.body["names"])
                        if (device.contains(n.get<std::string>())) dp[n.get<std::string>()] = device[n.get<std::string>()];
                    handler(json{{"type", "dp_report"}, {"dp", dp}});
                } else {
                    for (const auto& [k, v] : spec.body["dp"].items()) device[k] = v;
                    handler(json{{"type", "dp_write_result"}, {"status", "applied"}, {"readback", spec.body["dp"]}});
                }
            },
            [](std::function<void()> work) -> Status {
                work();
                return ok();
            });
    }
};

}  // namespace

// readable()/writable()/numeric() des Deskriptors: ein RO-F32-Punkt ist
// lesbar, nicht schreibbar und numerisch; U64 (Hex-String) und STR gelten
// nicht als numerisch; ein auf WriteOnly umgestellter Deskriptor ist
// schreibbar, aber nicht lesbar. Ausserdem muessen Typkonstante, DatapointId
// und catalog::at() dasselbe Deskriptor-Objekt liefern.
TEST_CASE("descriptor helpers: writable, readable, numeric; typed constant -> descriptor")
{
    const auto& pressure = dp::Fon_Current_Pressure.descriptor();
    CHECK(pressure.name == "Fon_Current_Pressure");
    CHECK(pressure.readable());
    CHECK_FALSE(pressure.writable());
    CHECK(pressure.numeric());

    CHECK(dp::Fon_Min_Pressure.descriptor().writable());
    CHECK_FALSE(dp::Device_Serial_Number.descriptor().numeric());   // U64 als Hex-String
    CHECK_FALSE(catalog::at(dp::Network_SSID).numeric());            // STR

    DatapointDescriptor write_only = pressure;
    write_only.access = Access::WriteOnly;
    CHECK(write_only.writable());
    CHECK_FALSE(write_only.readable());

    // Jede Typkonstante zeigt auf ihren eigenen Katalogeintrag.
    CHECK(&dp::System_Uptime.descriptor() == &catalog::at(dp::System_Uptime));
    CHECK(&catalog::at(DatapointId::System_Uptime) == &catalog::at(dp::System_Uptime));
}

// DatapointSnapshot als Wertcontainer: leer nach Konstruktion, set()
// ueberschreibt gleiche Namen, unbekannte Namen werden getrennt gefuehrt und
// zaehlen nicht zu size(). Der typisierte get() liefert den Wert, bei
// fehlendem Punkt UnknownDatapoint (mit Namen) und bei falsch typisierter
// Variante TypeMismatch.
TEST_CASE("DatapointSnapshot stores values, unknown names and typed access")
{
    DatapointSnapshot snapshot;
    CHECK(snapshot.empty());
    CHECK(snapshot.size() == 0);

    // Befuellen: zwei Werte (einer doppelt gesetzt) und ein unbekannter Name.
    snapshot.set("System_Uptime", std::uint32_t{5});
    snapshot.set("System_Uptime", std::uint32_t{6});   // ueberschreibt
    snapshot.set("Fon_Current_Pressure", 1.5f);
    snapshot.add_unknown("Future_Point");

    CHECK_FALSE(snapshot.empty());
    CHECK(snapshot.size() == 2);
    CHECK(snapshot.contains("System_Uptime"));
    CHECK_FALSE(snapshot.contains("Fon_Min_Pressure"));
    REQUIRE(snapshot.find("System_Uptime") != nullptr);
    CHECK(std::get<std::uint32_t>(*snapshot.find("System_Uptime")) == 6u);
    CHECK(snapshot.find("nope") == nullptr);
    CHECK(snapshot.unknown() == std::vector<std::string>{"Future_Point"});
    CHECK(snapshot.values().size() == 2);

    // Typisierter Zugriff: vorhandener und fehlender Punkt.
    auto uptime = snapshot.get(dp::System_Uptime);
    REQUIRE(uptime.has_value());
    CHECK(*uptime == 6u);
    auto missing = snapshot.get(dp::Fon_Min_Pressure);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == ErrorCode::UnknownDatapoint);
    CHECK(missing.error().datapoint == "Fon_Min_Pressure");

    // Falsche Variante -> TypeMismatch statt Exception.
    snapshot.set("Fon_Min_Pressure", std::uint8_t{1});
    auto wrong = snapshot.get(dp::Fon_Min_Pressure);
    REQUIRE_FALSE(wrong.has_value());
    CHECK(wrong.error().code == ErrorCode::TypeMismatch);
}

// DatapointWriteSet: typisiertes set() ist verkettbar und ueberschreibt
// denselben Punkt. set() per Name nimmt nur bekannte, schreibbare Punkte mit
// passendem Werttyp an (sonst UnknownDatapoint bzw. Ablehnung) und laesst
// den Bestand bei einem Fehler unveraendert. Der Wertebereich wird erst in
// validate() geprueft: ein Wert ausserhalb der Grenzen laesst sich setzen,
// macht das Set aber ungueltig. Nach clear() ist das Set leer und validate()
// meldet EmptySelection.
TEST_CASE("DatapointWriteSet: bookkeeping, access/type checks on set, range check on validate")
{
    DatapointWriteSet set;
    CHECK(set.empty());
    set.set(dp::Fon_Min_Pressure, 1.0f).set(dp::Fon_Min_Pressure, 1.5f);   // verkettbar, ueberschreibt
    REQUIRE(set.set("Fon_Max_Pressure", DatapointValue{3.0f}).has_value());
    CHECK(set.size() == 2);
    CHECK(std::get<float>(set.values().at("Fon_Min_Pressure")) == 1.5f);
    CHECK(set.validate().has_value());

    auto unknown = set.set("Nope", DatapointValue{1.0f});
    CHECK(unknown.error().code == ErrorCode::UnknownDatapoint);
    CHECK_FALSE(set.set("Fon_Current_Pressure", DatapointValue{1.0f}));         // RO
    CHECK_FALSE(set.set("Fon_Min_Pressure", DatapointValue{std::string("x")})); // Typ
    CHECK(set.size() == 2);
    CHECK(std::get<float>(set.values().at("Fon_Min_Pressure")) == 1.5f);

    set.set(dp::Fon_Min_Pressure, 99.0f);   // ausserhalb 0..10
    CHECK_FALSE(set.validate().has_value());

    set.clear();
    CHECK(set.empty());
    // Ein leerer Batch ist kein gueltiger Schreibauftrag.
    CHECK(set.validate().error().code == ErrorCode::EmptySelection);
}

// Synchrone Manager-Aufrufe per Name gegen das Fake-Geraet: read() liefert
// den decodierten Wert; ein unbekannter Name scheitert ohne Request; ein vom
// Geraet nicht gelieferter Punkt ergibt UnknownDatapoint mit Namen;
// read_names() buendelt mehrere Namen in einen dp_read. write() per Name
// schreibt ins Geraet, lehnt aber RO-Punkte (ReadOnlyDatapoint) und falsche
// Werttypen (TypeMismatch) schon clientseitig ab.
TEST_CASE("manager: dynamic read/write by name and read_names")
{
    Harness h;
    h.device["System_Uptime"] = 77;
    h.device["Fon_Min_Pressure"] = 1.25;

    // Lesen per Name.
    auto uptime = h.manager.read("System_Uptime");
    REQUIRE(uptime.has_value());
    CHECK(std::get<std::uint32_t>(*uptime) == 77u);

    auto unknown = h.manager.read("No_Such_Point");
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == ErrorCode::UnknownDatapoint);
    CHECK(h.requests.size() == 1);   // Unbekannter Name geht nicht ins Netz

    // Geraet liefert den Punkt nicht -> UnknownDatapoint mit Namen.
    auto silent = h.manager.read("System_RSSI");
    REQUIRE_FALSE(silent.has_value());
    CHECK(silent.error().datapoint == "System_RSSI");

    auto both = h.manager.read_names({"System_Uptime", "Fon_Min_Pressure"});
    REQUIRE(both.has_value());
    CHECK(both->size() == 2);
    CHECK(h.requests.back().body["names"].size() == 2);

    // Schreiben per Name: Erfolg, RO-Punkt, falscher Werttyp.
    auto written = h.manager.write("Fon_Min_Pressure", DatapointValue{1.75f});
    REQUIRE(written.has_value());
    CHECK(written->applied());
    CHECK(h.device["Fon_Min_Pressure"] == 1.75);

    auto read_only = h.manager.write("System_Uptime", DatapointValue{std::uint32_t{1}});
    REQUIRE_FALSE(read_only.has_value());
    CHECK(read_only.error().code == ErrorCode::ReadOnlyDatapoint);

    auto wrong_type = h.manager.write("Fon_Min_Pressure", DatapointValue{std::uint8_t{1}});
    REQUIRE_FALSE(wrong_type.has_value());
    CHECK(wrong_type.error().code == ErrorCode::TypeMismatch);
}

// Cache-Zugriffe sehen nur tatsaechlich empfangene Werte: vor dem ersten
// Report sind cached_raw/cached_snapshot/cached leer. Nach ingest_report
// tragen die Eintraege Wert, Qualitaet Good, Quelle und Report-Sequenz, und
// kein Zugriff erzeugt einen Request. mark_all_stale() setzt die Qualitaet
// auf Stale, behaelt die Werte aber (wird beim Verbindungsverlust gerufen;
// der Wert bleibt anzeigbar, Konzept §21.3).
TEST_CASE("manager: cached_raw, cached_snapshot and typed cached() only see received values")
{
    Harness h;
    // Leerer Cache vor dem ersten Report.
    CHECK_FALSE(h.manager.cached_raw("System_Uptime").has_value());
    CHECK(h.manager.cached_snapshot().empty());
    CHECK_FALSE(h.manager.cached(dp::System_Uptime).has_value());

    h.manager.ingest_report(json{{"System_Uptime", 12}, {"Fon_Current_Pressure", 2.5}},
                            DatapointSource::UnsolicitedReport, 9u);

    auto raw = h.manager.cached_raw("System_Uptime");
    REQUIRE(raw.has_value());
    CHECK(std::get<std::uint32_t>(raw->value) == 12u);
    CHECK(raw->quality == DataQuality::Good);
    CHECK(raw->source == DatapointSource::UnsolicitedReport);
    CHECK(raw->report_sequence == 9u);

    auto typed = h.manager.cached(dp::Fon_Current_Pressure);
    REQUIRE(typed.has_value());
    CHECK(typed->value == 2.5f);

    const auto snapshot = h.manager.cached_snapshot();
    CHECK(snapshot.size() == 2);
    CHECK(snapshot.contains("Fon_Current_Pressure"));
    CHECK(h.requests.empty());   // Cache-Zugriffe gehen nie ins Netz

    h.manager.mark_all_stale();
    CHECK(h.manager.cached_raw("System_Uptime")->quality == DataQuality::Stale);
    CHECK(h.manager.cached_snapshot().size() == 2);   // Werte bleiben erhalten
    auto stale = h.manager.cached(dp::Fon_Current_Pressure);
    REQUIRE(stale.has_value());
    CHECK(stale->quality == DataQuality::Stale);
    CHECK(stale->value == 2.5f);
}

// stage() per Name prueft sofort Name, Schreibbarkeit und Werttyp; ein
// abgelehnter Aufruf hinterlaesst kein Staging. Gueltige Eintraege (per Name
// und typisiert gemischt) gehen bei commit() als EIN dp_write mit beiden
// Punkten hinaus und das Staging ist danach leer; ein weiteres commit() ohne
// Aenderungen liefert EmptySelection.
TEST_CASE("manager: stage by name validates name, access and type")
{
    Harness h;
    // Abgelehnte Eintraege: unbekannt, read-only, falscher Typ.
    CHECK(h.manager.stage("Nope", DatapointValue{1.0f}).error().code == ErrorCode::UnknownDatapoint);
    CHECK(h.manager.stage("System_Uptime", DatapointValue{std::uint32_t{1}}).error().code ==
          ErrorCode::ReadOnlyDatapoint);
    CHECK(h.manager.stage("Fon_Min_Pressure", DatapointValue{std::uint8_t{1}}).error().code ==
          ErrorCode::TypeMismatch);
    CHECK_FALSE(h.manager.has_staged_changes());

    // Gueltiges Staging und Commit (das Fake-Geraet antwortet "applied").
    REQUIRE(h.manager.stage("Fon_Min_Pressure", DatapointValue{2.0f}).has_value());
    REQUIRE(h.manager.stage(dp::Fon_Max_Pressure, 4.0f).has_value());
    CHECK(h.manager.has_staged_changes());
    auto committed = h.manager.commit();
    REQUIRE(committed.has_value());
    CHECK(h.requests.back().body["dp"].size() == 2);
    CHECK_FALSE(h.manager.has_staged_changes());

    auto nothing = h.manager.commit();
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error().code == ErrorCode::EmptySelection);
}

// validate_constraints() prueft ein geplantes WriteSet gegen die
// Cross-Field-Regeln und nimmt fehlende Operanden aus dem Cache: Min unter
// dem gecachten Max ist ok, Min ueber dem gecachten Max ergibt
// ConstraintViolation, und wird Max im selben Set mit angehoben, ist es
// wieder gueltig. Die Pruefung laeuft rein lokal (kein Request).
TEST_CASE("manager: validate_constraints checks planned changes against the cache")
{
    Harness h;
    // Cache mit einer gueltigen Druckkette vorbelegen (0.5 < 1.0 < 3.0 < 5.0).
    h.manager.ingest_report(json{{"Fon_Alert_Low_Pressure", 0.5}, {"Fon_Min_Pressure", 1.0},
                                 {"Fon_Max_Pressure", 3.0}, {"Fon_Alert_High_Pressure", 5.0}},
                            DatapointSource::ExplicitRead, std::nullopt);

    DatapointWriteSet fine;
    fine.set(dp::Fon_Min_Pressure, 2.0f);
    CHECK(h.manager.validate_constraints(fine).has_value());

    DatapointWriteSet crossing;
    crossing.set(dp::Fon_Min_Pressure, 3.5f);   // ueber dem gecachten Max
    auto violated = h.manager.validate_constraints(crossing);
    REQUIRE_FALSE(violated.has_value());
    CHECK(violated.error().code == ErrorCode::ConstraintViolation);

    // Beide Seiten gleichzeitig verschoben: wieder konsistent.
    crossing.set(dp::Fon_Max_Pressure, 4.0f);
    CHECK(h.manager.validate_constraints(crossing).has_value());
    CHECK(h.requests.empty());
}

// subscribe_raw() meldet nur Aenderungen des genannten Punkts,
// subscribe_all() die aller Punkte. Ein erneut gemeldeter, unveraenderter
// Wert loest nichts aus. Nach reset() des Tokens bleibt die Namens-
// Subscription stumm, waehrend subscribe_all weiter benachrichtigt wird.
TEST_CASE("manager: subscribe_raw filters by name, subscribe_all sees everything")
{
    Harness h;
    std::vector<std::string> named, all;
    auto one = h.manager.subscribe_raw("System_Uptime", [&](const AnyDatapointChange& c) {
        named.emplace_back(c.descriptor->name);
    });
    auto every = h.manager.subscribe_all([&](const AnyDatapointChange& c) { all.emplace_back(c.descriptor->name); });

    h.manager.ingest_report(json{{"System_Uptime", 1}, {"System_RSSI", -60}}, DatapointSource::PeriodicPoll,
                            std::nullopt);
    // Unveraenderter Wert loest keine Benachrichtigung aus.
    h.manager.ingest_report(json{{"System_Uptime", 1}}, DatapointSource::PeriodicPoll, std::nullopt);

    CHECK(named == std::vector<std::string>{"System_Uptime"});
    CHECK(all.size() == 2);

    // Namens-Subscription abmelden; subscribe_all laeuft weiter.
    one.reset();
    h.manager.ingest_report(json{{"System_Uptime", 2}}, DatapointSource::PeriodicPoll, std::nullopt);
    CHECK(named.size() == 1);
    CHECK(all.size() == 3);
}

// ingest_report() gibt den decodierten Snapshot zurueck. Ein Report mit
// einem bekannten Punkt, einem unbekannten Namen und einem falsch
// typisierten Wert (String fuer ENUM) liefert den bekannten Wert; die beiden
// anderen landen in unknown() und der nicht decodierbare Wert gelangt nicht
// in den Cache.
TEST_CASE("manager: ingest_report returns the decoded snapshot and collects unknown names")
{
    Harness h;
    const auto snapshot = h.manager.ingest_report(
        json{{"System_Uptime", 3}, {"Future_Point", 1}, {"Fon_Current_State", "wrong-type"}},
        DatapointSource::UnsolicitedReport, std::nullopt);
    CHECK(snapshot.contains("System_Uptime"));
    CHECK(snapshot.unknown().size() == 2);
    CHECK_FALSE(h.manager.cached_raw("Fon_Current_State").has_value());
}

// every() mit Namensliste uebernimmt entweder alle Namen oder keinen:
// enthaelt die Liste einen unbekannten Namen, kommt UnknownDatapoint zurueck
// und auch der gueltige Name davor wird nicht eingeplant. Der erste Tick
// fragt deshalb nur den spaeter korrekt eingetragenen Punkt ab.
TEST_CASE("poller: every() by name is all-or-nothing")
{
    Harness h;
    h.auto_answer = false;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);

    auto bad = poller.every(1s, std::vector<std::string>{"System_Uptime", "Nope"});
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().code == ErrorCode::UnknownDatapoint);

    REQUIRE(poller.every(1s, std::vector<std::string>{"System_RSSI"}).has_value());
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);
    // Der fehlgeschlagene Aufruf hat nichts eingetragen (auch System_Uptime nicht).
    std::set<std::string> names;
    for (const auto& n : h.requests[0].body["names"]) names.insert(n.get<std::string>());
    CHECK(names == std::set<std::string>{"System_RSSI"});
}

// Lebenszyklus des Pollers: vor start() laeuft nichts; nach start() pollt
// der erste Tick. Waehrend pause() und nach stop() ist running() falsch und
// Ticks senden nichts, auch wenn Intervalle laengst abgelaufen sind. Nach
// resume() ist der Punkt sofort wieder faellig.
TEST_CASE("poller: pause/resume/stop control running() and ticks")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(1s, dp::System_Uptime);
    CHECK_FALSE(poller.running());

    // Gestartet: erster Tick liest.
    poller.start();
    CHECK(poller.running());
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    CHECK(h.requests.size() == 1);

    // Pausiert: trotz abgelaufenem Intervall kein Request.
    poller.pause();
    CHECK_FALSE(poller.running());
    poller.tick(t0 + 5s, t0);
    CHECK(h.requests.size() == 1);

    // resume() setzt das Raster neu auf: sofort faellig.
    poller.resume();
    CHECK(poller.running());
    poller.tick(t0 + 5500ms, t0);
    CHECK(h.requests.size() == 2);

    // Gestoppt: keine weiteren Requests.
    poller.stop();
    CHECK_FALSE(poller.running());
    poller.tick(t0 + 10s, t0);
    CHECK(h.requests.size() == 2);
}

// disable() nimmt einen zuvor mit every() eingeplanten Punkt wieder aus dem
// Zeitplan: von zwei eingetragenen Punkten fragt der erste Tick nur noch den
// verbliebenen ab.
TEST_CASE("poller: disable() removes datapoints from the schedule")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(1s, dp::System_Uptime, dp::System_RSSI);
    poller.disable(dp::System_RSSI);
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].body["names"] == json::array({"System_Uptime"}));
}

// set_class_interval() wirkt auf den von start_defaults() aufgebauten
// Zeitplan: mit Realtime = 250 ms ist nach dem Initialzyklus bei t0+250 ms
// genau ein weiterer Request faellig, und der enthaelt ausschliesslich
// Punkte der Klasse Realtime (die uebrigen Klassen haben laengere
// Intervalle).
TEST_CASE("poller: set_class_interval changes the intervals used by start_defaults")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.set_class_interval(PollClass::Realtime, 250ms);
    poller.start_defaults();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    const auto first = h.requests.size();
    REQUIRE(first >= 1);

    // Nach 250 ms sind nur die Realtime-Punkte wieder faellig.
    poller.tick(t0 + 250ms, t0);
    REQUIRE(h.requests.size() == first + 1);
    for (const auto& n : h.requests.back().body["names"])
        CHECK(catalog::find(n.get<std::string>())->poll_class == PollClass::Realtime);
}

// next_deadline() nennt dem Aufrufer den naechsten Faelligkeitszeitpunkt:
// TimePoint::max() solange der Poller nicht laeuft oder pausiert ist, "jetzt"
// direkt nach start() (Raster noch nicht aufgesetzt) und nach dem ersten
// Tick t0 + Intervall.
TEST_CASE("poller: next_deadline reports the next due time")
{
    Harness h;
    h.auto_answer = true;
    DatapointPoller poller(h.manager);
    const auto t0 = DatapointPoller::Clock::now();
    CHECK(poller.next_deadline(t0) == DatapointPoller::TimePoint::max());   // nicht gestartet

    poller.set_keepalive(0s);
    poller.every(2s, dp::System_Uptime);
    poller.start();
    CHECK(poller.next_deadline(t0) == t0);   // Raster noch nicht aufgesetzt -> sofort

    poller.tick(t0, t0);
    CHECK(poller.next_deadline(t0) == t0 + 2s);

    poller.pause();
    CHECK(poller.next_deadline(t0) == DatapointPoller::TimePoint::max());
}

// Ein Intervall von 0 ms darf die Raster-Fortschreibung nicht durch null
// teilen lassen: der Punkt gilt stattdessen bei jedem Tick als faellig. Da
// das Fake-Geraet sofort antwortet, erzeugen drei Ticks drei Requests.
TEST_CASE("poller: a zero interval polls on every tick instead of crashing")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(0ms, dp::System_Uptime);
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    poller.tick(t0 + 100ms, t0);
    poller.tick(t0 + 200ms, t0);
    CHECK(h.requests.size() == 3);
}
