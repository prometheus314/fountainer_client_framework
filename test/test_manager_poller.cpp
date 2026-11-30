// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointManager + DatapointPoller gegen einen Fake-Submit (ohne Netz):
// Cache-Semantik, Readback, Staging, Subscriptions, read_all-Namensliste,
// Poll-Raster/Coalescing/Keepalive.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <memory>
#include <thread>

#include <fountainer/datapoints/manager.hpp>
#include <fountainer/datapoints/poller.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Manager mit Fake-Submit, der NICHT selbst antwortet: jeder Request wird in
// `requests` protokolliert und sein Antwort-Handler in `handlers` geparkt.
// Der Test bestimmt so selbst, wann (und ob) die Antwort eintrifft.
struct Harness {
    DatapointManager manager;
    std::vector<protocol::RequestSpec> requests;
    std::vector<protocol::ResponseHandler> handlers;

    Harness()
    {
        manager.bind(
            [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
                requests.push_back(std::move(spec));
                handlers.push_back(std::move(handler));
            },
            // "Blocking" laeuft im Test inline.
            [](std::function<void()> work) -> Status {
                work();
                return ok();
            });
    }

    // Beantwortet den zuletzt abgesetzten Request mit `message`.
    void answer_last(json message) { handlers.back()(std::move(message)); }
};

}  // namespace

// async_read fuer zwei bekannte Punkte sendet einen dp_read mit genau diesen
// Namen. Die Antwort enthaelt zusaetzlich einen dem Katalog unbekannten
// Punkt (neuere Firmware): der Snapshot traegt die zwei decodierten Werte,
// der fremde Name steht in unknown() statt einen Fehler auszuloesen, und der
// Cache ist mit Qualitaet Good und Quelle ExplicitRead gefuellt.
TEST_CASE("read decodes, fills the cache and reports unknown names")
{
    Harness h;

    // Request absetzen und pruefen, was auf die Leitung ginge.
    std::optional<Result<DatapointSnapshot>> outcome;
    h.manager.async_read({"Fon_Current_Pressure", "System_Uptime"},
                         DatapointSource::ExplicitRead,
                         protocol::OperationPriority::InteractiveRead,
                         [&](Result<DatapointSnapshot> r) { outcome = std::move(r); });
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "dp_read");
    CHECK(h.requests[0].body["names"].size() == 2);

    // Geraeteantwort mit einem zusaetzlichen, unbekannten Punkt.
    h.answer_last({{"type", "dp_report"},
                   {"dp",
                    {{"Fon_Current_Pressure", 2.5},
                     {"System_Uptime", 1234},
                     {"Future_Datapoint", 1}}}});

    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK((*outcome)->size() == 2);
    CHECK((*outcome)->unknown() == std::vector<std::string>{"Future_Datapoint"});

    auto cached = h.manager.cached(dp::Fon_Current_Pressure);
    REQUIRE(cached.has_value());
    CHECK(cached->value == 2.5f);
    CHECK(cached->quality == DataQuality::Good);
    CHECK(cached->source == DatapointSource::ExplicitRead);
}

// Ein async_read mit leerer Namensliste wird sofort mit EmptySelection
// abgelehnt und erzeugt keinen Request: ein leerer dp_read wuerde auf dem
// lokalen Transport nur die fluechtigen Punkte liefern.
TEST_CASE("empty name list is refused")
{
    Harness h;
    std::optional<Result<DatapointSnapshot>> outcome;
    h.manager.async_read({}, DatapointSource::ExplicitRead,
                         protocol::OperationPriority::InteractiveRead,
                         [&](Result<DatapointSnapshot> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::EmptySelection);
    CHECK(h.requests.empty());
}

// async_read_all verlaesst sich nicht auf eine leere Namensliste, sondern
// schickt in einem einzigen dp_read alle kDatapointCount Katalognamen
// ausdruecklich mit.
TEST_CASE("read_all sends all wire names explicitly")
{
    Harness h;
    h.manager.async_read_all([](auto) {});
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].body["names"].size() == kDatapointCount);
}

// Ein gueltiger Schreibauftrag geht als dp_write mit dem JSON-Wert hinaus.
// Die Antwort "applied" samt Warnung und Readback wird ins WriteResult
// uebernommen (applied(), warning), und der Readback landet ohne weiteren
// dp_read im Cache mit Quelle WriteReadback.
TEST_CASE("write validates client-side and ingests the readback")
{
    Harness h;

    DatapointWriteSet changes;
    changes.set(dp::Fon_Min_Pressure, 2.5f);

    std::optional<Result<WriteResult>> outcome;
    h.manager.async_write(changes,
                          [&](Result<WriteResult> r) { outcome = std::move(r); });
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "dp_write");
    CHECK(h.requests[0].body["dp"]["Fon_Min_Pressure"] == 2.5);

    h.answer_last({{"type", "dp_write_result"},
                   {"status", "applied"},
                   {"warning", "nvs_save_failed"},
                   {"readback", {{"Fon_Min_Pressure", 2.5}}}});

    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    CHECK((*outcome)->applied());
    CHECK((*outcome)->warning == "nvs_save_failed");

    auto cached = h.manager.cached(dp::Fon_Min_Pressure);
    REQUIRE(cached.has_value());
    CHECK(cached->source == DatapointSource::WriteReadback);
}

// Ein Wert ausserhalb der Kataloggrenzen (99 bar bei erlaubten 0..10) wird
// bereits clientseitig mit OutOfRange abgelehnt; es wird kein Request an das
// Geraet geschickt.
TEST_CASE("out-of-range write fails before the network")
{
    Harness h;
    DatapointWriteSet changes;
    changes.set(dp::Fon_Min_Pressure, 99.0f);
    std::optional<Result<WriteResult>> outcome;
    h.manager.async_write(changes,
                          [&](Result<WriteResult> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}

// Lehnt das Geraet einen clientseitig gueltigen Schreibauftrag ab (Status
// "rejected" mit Fehlerliste), ist das kein Error: der Aufruf liefert ein
// WriteResult mit applied() == false und dem Ablehnungsgrund je Datenpunkt.
TEST_CASE("remote rejection is a result, not an error")
{
    Harness h;
    DatapointWriteSet changes;
    changes.set(dp::Fon_Event_Label, std::uint8_t{7});
    std::optional<Result<WriteResult>> outcome;
    h.manager.async_write(changes,
                          [&](Result<WriteResult> r) { outcome = std::move(r); });
    h.answer_last({{"type", "dp_write_result"},
                   {"status", "rejected"},
                   {"errors", {{"Fon_Event_Label", "out_of_range"}}}});
    REQUIRE(outcome->has_value());
    CHECK_FALSE((*outcome)->applied());
    REQUIRE((*outcome)->errors.size() == 1);
    CHECK((*outcome)->errors[0].reason == "out_of_range");
}

// Eine typisierte Subscription wird nur bei Wertaenderung gerufen: von drei
// Reports (1.0, 1.0, 2.0) kommen genau zwei Benachrichtigungen an. Verlaesst
// das Subscription-Token seinen Gueltigkeitsbereich, ist automatisch
// abgemeldet und ein weiterer Report wird nicht mehr zugestellt.
TEST_CASE("subscriptions fire on change with old value, RAII unsubscribes")
{
    Harness h;

    std::vector<float> seen;
    std::vector<std::optional<float>> old_values;
    {
        auto subscription = h.manager.subscribe(
            dp::Fon_Current_Pressure, [&](const DatapointChange<float>& change) {
                seen.push_back(change.value);
                old_values.push_back(change.old_value);
            });

        h.manager.ingest_report({{"Fon_Current_Pressure", 1.0}},
                                DatapointSource::UnsolicitedReport, 1);
        h.manager.ingest_report({{"Fon_Current_Pressure", 1.0}},
                                DatapointSource::UnsolicitedReport, 2);   // unveraendert
        h.manager.ingest_report({{"Fon_Current_Pressure", 2.0}},
                                DatapointSource::UnsolicitedReport, 3);
        CHECK(seen == std::vector<float>{1.0f, 2.0f});
        // Erster Wert ohne Vorgaenger, danach der zuvor gemeldete Wert.
        REQUIRE(old_values.size() == 2);
        CHECK_FALSE(old_values[0].has_value());
        CHECK(old_values[1] == 1.0f);
    }
    h.manager.ingest_report({{"Fon_Current_Pressure", 3.0}},
                            DatapointSource::UnsolicitedReport, 4);
    CHECK(seen.size() == 2);   // Token weg = abgemeldet
}

// Regression: ein Subscription-Token aus subscribe_all(),
// das den DatapointManager ueberlebt, griff bei reset() auf freigegebenen
// Speicher zu. Erwartet: reset() nach dem Ende des Managers ist harmlos
// (ASan-Gate) und das Token danach inaktiv.
TEST_CASE("a datapoint subscription may outlive the manager")
{
    Subscription token;
    {
        auto manager = std::make_unique<DatapointManager>();
        token = manager->subscribe_all([](const AnyDatapointChange&) {});
    }
    token.reset();
    CHECK_FALSE(token.active());
}

// Zwei gestagte Druckgrenzen gehen bei commit() als EIN dp_write mit beiden
// Punkten hinaus. Lehnt das Geraet ab, bleibt das Staging bestehen, damit die
// Anwendung korrigieren kann; erst discard_staged() leert es.
TEST_CASE("staging commits atomically and survives rejection")
{
    Harness h;
    // Staging aufbauen und lokal validieren.
    CHECK_FALSE(h.manager.has_staged_changes());
    CHECK(h.manager.stage(dp::Fon_Min_Pressure, 2.1f));
    CHECK(h.manager.stage(dp::Fon_Max_Pressure, 3.6f));
    CHECK(h.manager.has_staged_changes());
    CHECK(h.manager.validate_staged());

    // Commit -> ein dp_write mit beiden Punkten; Ablehnung erhaelt Staging.
    std::thread commit_thread;   // sync commit braucht die Antwort
    Result<WriteResult> result{unexpected_t{internal_error("pending")}};
    commit_thread = std::thread([&] { result = h.manager.commit(); });
    while (h.handlers.empty()) std::this_thread::yield();
    CHECK(h.requests.back().body["dp"].size() == 2);
    h.answer_last({{"type", "dp_write_result"}, {"status", "rejected"}});
    commit_thread.join();

    REQUIRE(result.has_value());
    CHECK_FALSE(result->applied());
    CHECK(h.manager.has_staged_changes());   // fuer Korrektur erhalten

    h.manager.discard_staged();
    CHECK_FALSE(h.manager.has_staged_changes());
}

// ---------------------------------------------------------------------------
// Poller
// ---------------------------------------------------------------------------

// Gleichzeitig faellige Punkte werden gebuendelt: beim ersten Tick stehen
// die 1-s-Gruppe (zwei Punkte) und der 5-s-Punkt gemeinsam in einem dp_read
// mit Prioritaet Polling. Eine Sekunde spaeter ist nur die 1-s-Gruppe wieder
// faellig und der zweite Request enthaelt genau diese zwei Namen.
TEST_CASE("poller coalesces due datapoints into one request")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.every(1s, dp::Fon_Current_Pressure, dp::Fon_Current_State);
    poller.every(5s, dp::System_RSSI);
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);   // alle drei zusammen faellig
    CHECK(h.requests[0].body["names"].size() == 3);
    CHECK(h.requests[0].priority == protocol::OperationPriority::Polling);

    // Antworten -> in_flight frei.
    h.answer_last({{"type", "dp_report"}, {"dp", json::object()}});

    poller.tick(t0 + 1s, t0 + 1s);
    REQUIRE(h.requests.size() == 2);   // nur die 1-s-Gruppe
    CHECK(h.requests[1].body["names"].size() == 2);
}

// Solange die Antwort auf einen Poll-Request aussteht, wird derselbe Punkt
// nicht erneut angefragt: zwei weitere faellige Ticks erzeugen keinen
// Request, sondern zaehlen skipped_inflight hoch. Erst nach der Antwort
// sendet der naechste faellige Tick wieder.
TEST_CASE("poller does not stack requests while one is in flight")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.every(1s, dp::Fon_Current_Pressure);
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    poller.tick(t0 + 1s, t0);    // Antwort steht noch aus
    poller.tick(t0 + 2s, t0);
    CHECK(h.requests.size() == 1);
    CHECK(poller.stats().skipped_inflight == 2);

    h.answer_last({{"type", "dp_report"}, {"dp", json::object()}});
    poller.tick(t0 + 3s, t0);
    CHECK(h.requests.size() == 2);
}

// Kommt der naechste Tick erst zehn Sekunden nach dem ersten (Intervall
// 1 s), werden die verpassten Zyklen nicht nachgeholt: es entsteht genau ein
// weiterer Request, die ausgelassenen Zyklen stehen in missed_deadlines.
TEST_CASE("missed cycles are skipped, not replayed")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.every(1s, dp::Fon_Current_Pressure);
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    h.answer_last({{"type", "dp_report"}, {"dp", json::object()}});

    poller.tick(t0 + 10s, t0);   // 9 Zyklen verpasst
    CHECK(h.requests.size() == 2);
    CHECK(poller.stats().missed_deadlines >= 8);
}

// Ein mit once() eingetragener Punkt wird beim ersten Tick gelesen und
// danach nicht mehr, egal wie viel Zeit vergeht. Erst on_reconnected() macht
// ihn wieder faellig, sodass er nach einem Reconnect genau einmal neu
// gelesen wird.
TEST_CASE("once-datapoints are read exactly once per connection")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.once(dp::Device_Serial_Number);
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);
    h.answer_last({{"type", "dp_report"}, {"dp", json::object()}});
    poller.tick(t0 + 1s, t0);
    CHECK(h.requests.size() == 1);

    poller.on_reconnected();     // Resync nach Reconnect
    poller.tick(t0 + 2s, t0);
    CHECK(h.requests.size() == 2);
}

// Ohne eingeplante Punkte und mit Keepalive 240 s sendet der Poller nichts,
// solange zuletzt erst kuerzlich gesendet wurde (last_tx). Nach 241 s Stille
// liest er als Keepalive System_Uptime mit Prioritaet Background und zaehlt
// stats().keepalives hoch; liegt last_tx danach wieder frisch, bleibt der
// naechste Tick stumm.
TEST_CASE("keepalive fires only when the session is silent")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{240});
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    CHECK(h.requests.empty());

    poller.tick(t0 + 241s, t0);   // still seit 241 s
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].body["names"] == json::array({"System_Uptime"}));
    CHECK(h.requests[0].priority == protocol::OperationPriority::Background);
    CHECK(poller.stats().keepalives == 1);

    // Frisch gesendet -> kein Keepalive.
    h.answer_last({{"type", "dp_report"}, {"dp", json::object()}});
    poller.tick(t0 + 242s, t0 + 241s);
    CHECK(h.requests.size() == 1);
}

// start_defaults() plant den ganzen Katalog nach seinen Poll-Klassen ein.
// Beim ersten Tick ist alles faellig: die Requests zusammen muessen jeden
// Punkt ausser den sechs als Disabled markierten (Passwoerter und
// Kommando-Punkte) enthalten, und keiner dieser sechs darf auftauchen.
TEST_CASE("start_defaults maps the poll classes from the generated catalog")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.start_defaults();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE_FALSE(h.requests.empty());

    // Disabled-Punkte (sensibel/Kommando) duerfen nie automatisch laufen.
    std::size_t polled = 0;
    for (const auto& request : h.requests) {
        for (const auto& name : request.body["names"]) {
            polled++;
            CHECK(name != "Network_Password");
            CHECK(name != "Backup_Password");
            CHECK(name != "Network_Save");
            CHECK(name != "Log_Command");
            CHECK(name != "Web_Password");
            CHECK(name != "Script_Command");
        }
    }
    CHECK(polled == kDatapointCount - 6);

    // Mehr als 100 Namen passen nicht in einen Request: der Poller teilt
    // auf und zaehlt jeden Teil-Request einzeln.
    CHECK(h.requests.size() == 2);
    for (const auto& request : h.requests) {
        CHECK(request.body["names"].size() <= 100);
    }
    CHECK(poller.stats().requests == h.requests.size());
}

// Scheitert ein Poll-Request (hier: Timeout), zaehlt die Statistik den
// Fehlschlag, und die Punkte sind wieder frei: der naechste faellige Tick
// fragt sie erneut ab statt sie als "in flight" zu ueberspringen.
TEST_CASE("a failed poll request is counted and releases its datapoints")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(std::chrono::seconds{0});
    poller.every(1s, dp::Fon_Current_Pressure);
    poller.start();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.handlers.size() == 1);
    h.handlers[0](fail(timeout_error("dp_read")));
    CHECK(poller.stats().failures == 1);

    poller.tick(t0 + 1s, t0 + 1s);
    CHECK(h.requests.size() == 2);
    CHECK(poller.stats().skipped_inflight == 0);
}

// Ein dp_write_result mit falsch typisierten Feldern oder eines, das gar
// kein Objekt ist, wird zu MalformedMessage statt eine Exception durch den
// Antwortpfad zu werfen.
TEST_CASE("a malformed write result fails instead of throwing")
{
    for (const json& reply : {json{{"type", "dp_write_result"}, {"status", 5}},
                              json::array({1, 2})}) {
        Harness h;
        DatapointWriteSet changes;
        changes.set(dp::Fon_Event_Label, std::uint8_t{7});
        std::optional<Result<WriteResult>> outcome;
        h.manager.async_write(changes,
                              [&](Result<WriteResult> r) { outcome = std::move(r); });
        REQUIRE_NOTHROW(h.answer_last(reply));
        REQUIRE(outcome.has_value());
        REQUIRE_FALSE(outcome->has_value());
        CHECK(outcome->error().code == ErrorCode::MalformedMessage);
    }
}

// Fehlergruende im dp_write_result: ein einzelnes "error"-Feld wird zu
// einem Eintrag ohne Datenpunktnamen, ein Grund, der kein String ist,
// erscheint als JSON-Text.
TEST_CASE("write result collects a single error and non-string reasons")
{
    Harness h;
    DatapointWriteSet changes;
    changes.set(dp::Fon_Event_Label, std::uint8_t{7});
    std::optional<Result<WriteResult>> outcome;
    h.manager.async_write(changes,
                          [&](Result<WriteResult> r) { outcome = std::move(r); });
    h.answer_last({{"type", "dp_write_result"},
                   {"status", "rejected"},
                   {"error", "busy"},
                   {"errors", {{"Fon_Event_Label", 17}}}});
    REQUIRE(outcome->has_value());
    REQUIRE((*outcome)->errors.size() == 2);
    CHECK((*outcome)->errors[0].datapoint == "Fon_Event_Label");
    CHECK((*outcome)->errors[0].reason == "17");
    CHECK((*outcome)->errors[1].datapoint.empty());
    CHECK((*outcome)->errors[1].reason == "busy");
}

// Regression: Eine Leseantwort, die kein JSON-Objekt ist, liess den
// Antwortpfad eine Exception werfen (auf dem IO-Thread). Erwartet: kein
// Wurf, der Aufrufer erhaelt MalformedMessage.
TEST_CASE("a read response that is not an object fails instead of throwing")
{
    Harness h;
    std::optional<Result<DatapointSnapshot>> seen;
    h.manager.async_read({"System_Uptime"}, DatapointSource::ExplicitRead,
                         protocol::OperationPriority::InteractiveRead,
                         [&](Result<DatapointSnapshot> r) { seen = std::move(r); });
    REQUIRE(h.handlers.size() == 1);
    REQUIRE_NOTHROW(h.handlers[0](nlohmann::json::array({1, 2})));
    REQUIRE(seen.has_value());
    REQUIRE_FALSE(seen->has_value());
    CHECK(seen->error().code == ErrorCode::MalformedMessage);
}
