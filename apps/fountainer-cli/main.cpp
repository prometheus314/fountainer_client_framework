// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// fountainer-cli — Kommandozeilen-Client AUF der Framework-API (Konzept §25:
// Werkzeuge benutzen dieselbe Public API wie spaetere Anwendungen).
//
//   fountainer-cli <config.json> info
//   fountainer-cli <config.json> read <name> [...]
//   fountainer-cli <config.json> read-all
//   fountainer-cli <config.json> write <name>=<wert> [...]
//   fountainer-cli <config.json> watch [intervall_ms] [name ...]
//   fountainer-cli <config.json> logs [prev|all]
//   fountainer-cli <config.json> command <set_state On|Off|Auto|Manual |
//                                         turn_on <sekunden> | restart | reboot>
//   fountainer-cli <config.json> raw <typ> [json-body]
//   fountainer-cli <config.json> script     # fountain.sequence der Config
//
// Konfiguration: JSON-Datei wie config/client*.json (siehe config.hpp).
//
// Aufbau: main() laedt die Config, verbindet und ruft ueber kCommands genau
// eine cmd_*-Funktion auf. Nutzdaten gehen auf stdout, Statuszeilen und
// Fehler auf stderr.
//
// Exit-Codes (fuer alle Kommandos gleich):
//   0  Erfolg
//   1  Laufzeit-/Geraetefehler: Config nicht ladbar, Verbindung oder Request
//      fehlgeschlagen, Geraet hat Write oder Kommando abgelehnt
//   2  Aufruffehler: unbekanntes Kommando, fehlende oder ungueltige
//      Argumente (wird vor dem ersten Request an das Geraet erkannt)
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fountainer/client.hpp>
#include <fountainer/config.hpp>
#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/logging/logger.hpp>
#include <fountainer/protocol/fountain_messages.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

namespace {

// Exit-Codes, siehe Kopfkommentar.
constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;

// Alles, was ein Kommando braucht: verbundener Client, geladene Config,
// Geraetedaten aus dem Handshake und die Argumente hinter dem Kommandonamen.
struct Invocation {
    Client& client;
    const Config& config;
    const ConnectionInfo& connection;
    std::vector<std::string> args;
};

// --- Signale ----------------------------------------------------------------

// Abbruchwunsch per Signal; beendet die Schleifen von watch und script.
std::atomic<bool> g_stop{false};

// Signalhandler (SIGINT/SIGTERM): setzt nur das Abbruch-Flag.
void handle_signal(int) { g_stop = true; }

// Leitet SIGINT und SIGTERM auf das Abbruch-Flag um. Nur die dauerhaft
// laufenden Kommandos (watch, script) rufen das auf; alle anderen behalten
// das Standardverhalten (sofortiges Prozessende).
void install_stop_signals()
{
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
}

// --- Ausgabe ----------------------------------------------------------------

// Fehler auf stderr ausgeben; liefert immer kExitFailure, damit Aufrufer
// das Ergebnis direkt als Exit-Code verwenden koennen.
int print_error(const Error& error)
{
    std::cerr << "error: " << error.to_string() << '\n';
    return kExitFailure;
}

// Aufruffehler auf stderr ausgeben; liefert immer kExitUsage.
int usage_error(const std::string& message)
{
    std::cerr << message << '\n';
    return kExitUsage;
}

// Alle Werte eines Snapshots als "Name = Wert" ausgeben, formatiert mit den
// Katalog-Metadaten. Der Snapshot enthaelt nur Katalognamen; vom Geraet als
// unbekannt gemeldete Namen erscheinen als "? (unknown)".
void print_snapshot(const DatapointSnapshot& snapshot)
{
    for (const auto& [name, value] : snapshot.values()) {
        const DatapointDescriptor& descriptor = *catalog::find(name);
        std::cout << descriptor.name << " = "
                  << to_display_string(descriptor, value) << '\n';
    }
    for (const auto& name : snapshot.unknown()) {
        std::cout << name << " = ? (unknown)\n";
    }
}

// Logeintraege zeilenweise als "Sequenz [Level] Text" ausgeben.
void print_records(const std::vector<LogRecord>& records)
{
    for (const auto& record : records) {
        std::cout << record.sequence << " [" << int(record.level) << "] "
                  << record.text << '\n';
    }
}

// --- Argumente auswerten ----------------------------------------------------

// Nicht negative Ganzzahl aus einem Kommandozeilenargument; nullopt bei
// Nicht-Ziffern, leerem Text oder Ueberlauf (statt einer Exception aus stol).
std::optional<long> parse_count(const std::string& text)
{
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    try {
        return std::stol(text);
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

// Text eines Kommandozeilenwerts -> JSON-Rohwert passend zum Datenpunkttyp.
// Bool: "1", "true" und "on" sind wahr, alles andere falsch. Str und U64
// (Hex-Text) bleiben Text, alle uebrigen Typen werden als Zahl geparst.
Result<nlohmann::json> raw_value_from_text(const DatapointDescriptor& descriptor,
                                           const std::string& text)
{
    switch (descriptor.type) {
    case DatapointType::Bool:
        // Nur eindeutige Schreibweisen; ein Tippfehler wird nicht zu false.
        if (text == "1" || text == "true" || text == "on") return nlohmann::json(true);
        if (text == "0" || text == "false" || text == "off") return nlohmann::json(false);
        return fail(validation_error(
            ErrorCode::TypeMismatch,
            std::string(descriptor.name) + ": '" + text +
                "' is not a boolean (1/0, true/false, on/off)",
            std::string(descriptor.name)));
    case DatapointType::Str:
    case DatapointType::U64:
        return nlohmann::json(text);
    default:
        break;
    }
    try {
        // Die ganze Eingabe muss Zahl sein ("12abc" ist keine).
        std::size_t used = 0;
        const double number = std::stod(text, &used);
        if (used != text.size()) throw std::invalid_argument(text);
        return nlohmann::json(number);
    } catch (const std::exception&) {
        const std::string name(descriptor.name);
        return fail(validation_error(ErrorCode::TypeMismatch,
                                     name + ": '" + text + "' is not a number",
                                     name));
    }
}

// "Name=Wert" -> WriteSet-Eintrag mit katalogbasierter Typkonvertierung.
// Fehler bei fehlendem '=', unbekanntem Namen, Nicht-Zahl oder einem Wert,
// den der Katalog ablehnt (Bereich, Laenge, nur lesbar).
Status parse_assignment(DatapointWriteSet& changes, const std::string& assignment)
{
    const auto eq = assignment.find('=');
    if (eq == std::string::npos) {
        return fail(validation_error(ErrorCode::ConstraintViolation,
                                     "expected <name>=<value>: " + assignment));
    }
    const std::string name = assignment.substr(0, eq);
    const std::string text = assignment.substr(eq + 1);

    const DatapointDescriptor* descriptor = catalog::find(name);
    if (descriptor == nullptr) {
        return fail(validation_error(ErrorCode::UnknownDatapoint,
                                     "unknown datapoint '" + name + "'", name));
    }

    auto raw = raw_value_from_text(*descriptor, text);
    if (!raw) return fail(raw.error());
    auto value = value_from_json(*descriptor, *raw);
    if (!value) return fail(value.error());
    return changes.set(name, std::move(*value));
}

// Zustandsname der Kommandozeile ("On", "Off", "Auto", "Manual";
// case-sensitiv wie auf dem Draht) -> FountainState; nullopt bei Unbekanntem.
std::optional<FountainState> parse_state(const std::string& text)
{
    for (const auto state : {FountainState::On, FountainState::Off,
                             FountainState::Auto, FountainState::Manual}) {
        if (text == to_string(state)) return state;
    }
    return std::nullopt;
}

// --- Client aus der Config aufbauen -----------------------------------------

// Heuristik fuer verify_hostname=auto: nur Ziffern und Punkte (IPv4) oder
// ein Doppelpunkt (IPv6) gelten als IP-Adresse statt DNS-Name.
bool is_ip_literal(const std::string& host)
{
    return host.find_first_not_of("0123456789.") == std::string::npos ||
           host.find(':') != std::string::npos;
}

// Uebersetzt tls.verify_hostname in die Identitaetspolicy: "off" und "auto"
// bei einer IP-Adresse pruefen nur die Kette gegen die private CA
// (DHCP-Geraete-IP ohne IP-SAN), sonst wird der DNS-Name mitgeprueft.
EndpointIdentityPolicy identity_policy(const Config& config)
{
    const auto& mode = config.tls.verify_hostname;
    if (mode == "off" || (mode == "auto" && is_ip_literal(config.device.host))) {
        return EndpointIdentityPolicy::VerifyCertificateChainOnly;
    }
    return EndpointIdentityPolicy::VerifyDnsName;
}

// Config-Datei -> Framework-Objekte.
// Setzt TLS-Zugangsdaten samt Identitaetspruefung des Endpunkts, erwartete
// device_id, HMAC-Schluessel sowie Timeouts und Reconnect-Verhalten. Fehler
// kommen von set_tls(), set_hmac() oder dem Laden der Schluesseldatei.
Result<void> configure(Client& client, const Config& config)
{
    auto tls = TlsCredentials::mutual_tls(config.tls.ca_file,
                                          config.tls.client_cert_file,
                                          config.tls.client_key_file,
                                          identity_policy(config));
    // verify_peer=false schaltet die Zertifikatspruefung der Gegenstelle
    // ganz ab — nur ueber die ausdruecklich "unsafe" benannte Option.
    if (!config.tls.verify_peer) {
        tls.set_unsafe_options(UnsafeTlsOptions{.disable_peer_verification = true});
    }
    if (auto status = client.security().set_tls(std::move(tls)); !status) {
        return status;
    }

    // Geraeteidentitaet und HMAC-Schluessel fuer den Fountain-Handshake.
    client.security().set_expected_device_id(config.fountain.device_id);
    auto hmac = HmacCredentials::from_file(config.fountain.kid,
                                           config.fountain.hmac_key_file);
    if (!hmac) return fail(hmac.error());
    if (auto status = client.security().set_hmac(std::move(*hmac)); !status) {
        return status;
    }

    // Timeouts und Reconnect-Backoff aus der Config uebernehmen.
    client.options().connect_timeout = config.connection.connect_timeout;
    client.options().transport_idle_timeout = config.connection.idle_timeout;
    client.options().handshake_timeout = config.fountain.handshake_timeout;
    client.options().reconnect.enabled = config.connection.auto_reconnect;
    client.options().reconnect.initial_delay = config.connection.reconnect_initial;
    client.options().reconnect.max_delay = config.connection.reconnect_max;
    return ok();
}

// --- Rohnachrichten (raw, script) -------------------------------------------

// Sendet eine Rohnachricht passend zu ihrem Typ: Typen mit definierter
// Antwort als Request (Ergebnis = Antwort-Body), alle anderen
// fire-and-forget (Ergebnis = nullopt). Ein Typ ausserhalb der
// Nachrichtentabelle ist ein Fehler, es wird nichts gesendet.
Result<std::optional<nlohmann::json>> exchange(Client& client,
                                               protocol::RequestSpec spec)
{
    const auto* meta = protocol::find_meta(spec.type);
    if (meta == nullptr) {
        return fail(validation_error(ErrorCode::ConstraintViolation,
                                     "unknown message type '" + spec.type + "'"));
    }
    if (!meta->request) {
        client.raw().send(spec.type, spec.body);
        return std::optional<nlohmann::json>{};
    }
    auto response = client.raw().request(std::move(spec));
    if (!response) return fail(response.error());
    return std::optional<nlohmann::json>{std::move(*response)};
}

// --- Kommandos --------------------------------------------------------------

// info: Geraetedaten aus dem Handshake, ohne weiteren Request.
int cmd_info(const Invocation& call)
{
    const ConnectionInfo& info = call.connection;
    std::cout << "device_id: " << info.device_id << '\n'
              << "serial:    " << info.serial << '\n'
              << "firmware:  " << info.firmware_version << '\n'
              << "hw_rev:    " << info.hardware_revision << '\n'
              << "protocol:  v" << int(info.protocol_version) << '\n'
              << "auth:      " << info.auth_scheme << " kid=" << info.auth_kid
              << '\n';
    return kExitOk;
}

// read: die genannten Datenpunkte in einem Request lesen und ausgeben.
int cmd_read(const Invocation& call)
{
    if (call.args.empty()) return usage_error("usage: read <name> [...]");

    auto snapshot = call.client.datapoints().read_names(call.args);
    if (!snapshot) return print_error(snapshot.error());
    print_snapshot(*snapshot);
    return kExitOk;
}

// read-all: alle Datenpunkte lesen; die Anzahl geht auf stderr, damit stdout
// reine Werte bleibt.
int cmd_read_all(const Invocation& call)
{
    auto snapshot = call.client.datapoints().read_all();
    if (!snapshot) return print_error(snapshot.error());
    print_snapshot(*snapshot);
    std::cerr << snapshot->size() << " datapoints\n";
    return kExitOk;
}

// write: alle Zuweisungen als EIN atomarer Batch schreiben. Eine ungueltige
// Zuweisung ist ein Aufruffehler (nichts wird gesendet); lehnt das Geraet
// ab, werden die Gruende je Datenpunkt genannt, sonst folgt das Readback.
int cmd_write(const Invocation& call)
{
    if (call.args.empty()) return usage_error("usage: write <name>=<value> [...]");

    DatapointWriteSet changes;
    for (const auto& assignment : call.args) {
        if (auto status = parse_assignment(changes, assignment); !status) {
            print_error(status.error());
            return kExitUsage;
        }
    }

    auto result = call.client.datapoints().write(changes);
    if (!result) return print_error(result.error());
    if (!result->applied()) {
        std::cerr << "rejected:\n";
        for (const auto& error : result->errors) {
            std::cerr << "  " << error.datapoint << ": " << error.reason << '\n';
        }
        return kExitFailure;
    }

    std::cout << "applied";
    if (result->warning) std::cout << " (warning: " << *result->warning << ")";
    std::cout << "\nreadback:\n";
    print_snapshot(result->readback);
    return kExitOk;
}

// Gibt die abschliessende Poll-Statistik von watch auf stderr aus (stdout
// bleibt reine Werte).
void print_poll_stats(Client& client)
{
    const auto stats = client.polling().stats();
    std::cerr << "\npoll stats: requests=" << stats.requests
              << " coalesced=" << stats.coalesced_points
              << " skipped=" << stats.skipped_inflight
              << " missed=" << stats.missed_deadlines
              << " keepalives=" << stats.keepalives
              << " failures=" << stats.failures << '\n';
}

// watch [intervall_ms] [name ...]: pollt zyklisch und gibt jede
// Wertaenderung mit ihrer Quelle aus, bis SIGINT/SIGTERM eintrifft. Ein rein
// numerisches erstes Argument ist das Intervall (Standard 1000 ms). Ohne
// Namen laufen die Poll-Klassen des Katalogs (das Intervall ist dann ohne
// Wirkung), sonst die genannten Punkte im Intervall.
int cmd_watch(const Invocation& call)
{
    std::chrono::milliseconds interval{1000};
    std::vector<std::string> names = call.args;
    if (!names.empty() &&
        names.front().find_first_not_of("0123456789") == std::string::npos) {
        const auto ms = parse_count(names.front());
        if (!ms) {
            return usage_error("watch: interval '" + names.front() +
                               "' is too large");
        }
        interval = std::chrono::milliseconds(*ms);
        names.erase(names.begin());
    }

    Client& client = call.client;

    // Jede Cache-Aenderung eines beliebigen Datenpunkts ausgeben.
    auto subscription = client.datapoints().subscribe_all(
        [](const AnyDatapointChange& change) {
            // endl: bei Pipe-Ausgabe (Docker) sofort sichtbar
            std::cout << change.descriptor->name << " = "
                      << to_display_string(*change.descriptor, change.value)
                      << "   [" << to_string(change.source) << "]" << std::endl;
        });

    if (names.empty()) {
        client.polling().start_defaults();
    } else {
        // Unbekannte oder nicht lesbare Namen: nichts wird gepollt.
        if (auto status = client.polling().every(interval, names); !status) {
            print_error(status.error());
            return kExitUsage;
        }
        client.polling().start();
    }

    // Laufen lassen, bis ein Signal das Abbruch-Flag setzt.
    install_stop_signals();
    while (!g_stop) {
        std::this_thread::sleep_for(200ms);
    }

    print_poll_stats(client);
    return kExitOk;
}

// logs [prev|all]: "prev" zeigt eine Seite aus dem Log des vorherigen Boots
// samt boot_id und available-Flag, "all" holt das Runtime-Log paginiert
// komplett, jeder andere Modus (auch keiner) genau eine Seite davon.
int cmd_logs(const Invocation& call)
{
    const std::string mode = call.args.empty() ? "" : call.args[0];

    if (mode == "prev") {
        auto batch = call.client.logs().read_previous({});
        if (!batch) return print_error(batch.error());
        std::cout << "boot_id=" << batch->boot_id
                  << " available=" << (batch->previous_boot_available ? "yes" : "no")
                  << " records=" << batch->records.size() << '\n';
        print_records(batch->records);
        return kExitOk;
    }

    if (mode == "all") {
        auto records = call.client.logs().read_all();
        if (!records) return print_error(records.error());
        print_records(*records);
        std::cerr << records->size() << " records\n";
        return kExitOk;
    }

    auto batch = call.client.logs().read({});
    if (!batch) return print_error(batch.error());
    print_records(batch->records);
    std::cerr << batch->records.size() << " records\n";
    return kExitOk;
}

// Fuehrt das Unterkommando von "command" aus. Das aeussere optional ist
// leer, wenn Unterkommando oder Argument ungueltig sind (die Meldung ist
// dann schon ausgegeben); sonst enthaelt es das Ergebnis des Requests.
std::optional<Result<CommandResult>> dispatch_device_command(
    Client& client, const std::vector<std::string>& args)
{
    const std::string& name = args[0];

    if (name == "set_state" && args.size() == 2) {
        const auto state = parse_state(args[1]);
        if (!state) {
            std::cerr << "unknown state '" << args[1] << "'\n";
            return std::nullopt;
        }
        return client.commands().set_state(*state);
    }
    if (name == "turn_on" && args.size() == 2) {
        const auto seconds = parse_count(args[1]);
        if (!seconds) {
            std::cerr << "turn_on: '" << args[1] << "' is not a number of seconds\n";
            return std::nullopt;
        }
        return client.commands().turn_on_for(std::chrono::seconds(*seconds));
    }
    if (name == "restart") return client.commands().restart_pump();
    if (name == "reboot") return client.commands().reboot();

    // Auch set_state/turn_on mit falscher Argumentzahl landen hier.
    std::cerr << "unknown command '" << name << "'\n";
    return std::nullopt;
}

// command: sendet set_state <Zustand>, turn_on <Sekunden>, restart (Pumpe)
// oder reboot (Geraet) und gibt applied/rejected aus; bei Ablehnung mit dem
// Grund des Geraets (Exit-Code 1).
int cmd_command(const Invocation& call)
{
    if (call.args.empty()) {
        return usage_error("usage: command <set_state <On|Off|Auto|Manual> | "
                           "turn_on <seconds> | restart | reboot>");
    }

    const auto outcome = dispatch_device_command(call.client, call.args);
    if (!outcome) return kExitUsage;
    const Result<CommandResult>& result = *outcome;
    if (!result) return print_error(result.error());

    std::cout << result->command << ": "
              << (result->applied() ? "applied" : "rejected");
    if (result->error) std::cout << " (" << *result->error << ")";
    std::cout << '\n';
    return result->applied() ? kExitOk : kExitFailure;
}

// raw <typ> [json-body]: Escape-Hatch fuer Diagnose. Typen ohne definierte
// Antwort werden nur gesendet, alle anderen als Request, dessen Antwort
// formatiert ausgegeben wird. Ungueltiges JSON oder ein unbekannter
// Nachrichtentyp sind Aufruffehler.
int cmd_raw(const Invocation& call)
{
    if (call.args.empty()) return usage_error("usage: raw <type> [json-body]");

    protocol::RequestSpec spec;
    spec.type = call.args[0];
    if (call.args.size() > 1) {
        spec.body = nlohmann::json::parse(call.args[1], nullptr, false);
        if (spec.body.is_discarded()) return usage_error("invalid JSON body");
    }
    if (protocol::find_meta(spec.type) == nullptr) {
        return usage_error("unknown message type '" + spec.type + "'");
    }

    auto response = exchange(call.client, std::move(spec));
    if (!response) return print_error(response.error());
    if (*response) {
        std::cout << (*response)->dump(2) << '\n';
    } else {
        std::cout << "sent (fire-and-forget)\n";
    }
    return kExitOk;
}

// Spielt einen Schritt der Sequenz ab: optionale Pause, dann senden. Die
// Antwort geht als JSON auf stdout; ein Fehler wird nur auf stderr gemeldet.
void play_step(Client& client, const FountainStep& step)
{
    if (step.delay.count() > 0) std::this_thread::sleep_for(step.delay);

    protocol::RequestSpec spec;
    spec.type = step.type;
    spec.body = step.body;
    spec.timeout = step.timeout;

    auto response = exchange(client, std::move(spec));
    if (!response) {
        std::cerr << step.type << " -> " << response.error().to_string() << '\n';
        return;
    }
    // Fire-and-forget-Typen haben keine Antwort und erzeugen keine Zeile.
    if (*response) std::cout << step.type << " -> " << (*response)->dump() << '\n';
}

// script: fountain.sequence der Config seriell abspielen — ein duennes
// Werkzeug ueber raw() (Docker-Kampagnen, siehe docker-compose.yml). Ein
// fehlgeschlagener Schritt bricht die Sequenz nicht ab und aendert den
// Exit-Code nicht. Mit fountain.loop wiederholt sie sich bis zum
// Abbruchsignal. Die Nachrichtentypen hat load_config() bereits geprueft.
int cmd_script(const Invocation& call)
{
    install_stop_signals();
    const auto& fountain = call.config.fountain;
    do {
        for (const auto& step : fountain.sequence) {
            if (g_stop) return kExitOk;
            play_step(call.client, step);
        }
    } while (fountain.loop && !fountain.sequence.empty() && !g_stop);
    return kExitOk;
}

// --- Kommandotabelle --------------------------------------------------------

// Ein Unterkommando: Name auf der Kommandozeile und ausfuehrende Funktion
// (Rueckgabe = Exit-Code).
struct Command {
    std::string_view name;
    int (*run)(const Invocation&);
};

// Alle Unterkommandos; die Reihenfolge bestimmt die Usage-Zeile.
constexpr Command kCommands[] = {
    {"info", cmd_info},       {"read", cmd_read},   {"read-all", cmd_read_all},
    {"write", cmd_write},     {"watch", cmd_watch}, {"logs", cmd_logs},
    {"command", cmd_command}, {"raw", cmd_raw},     {"script", cmd_script},
};

// Sucht ein Unterkommando nach Namen; nullptr, wenn es keins gibt.
const Command* find_command(std::string_view name)
{
    for (const auto& command : kCommands) {
        if (command.name == name) return &command;
    }
    return nullptr;
}

// Gibt die Usage-Zeile mit allen Kommandonamen auf stderr aus; liefert
// kExitUsage.
int print_usage(const char* program)
{
    std::cerr << "usage: " << program << " <config.json> <";
    const char* separator = "";
    for (const auto& command : kCommands) {
        std::cerr << separator << command.name;
        separator = "|";
    }
    std::cerr << "> [args...]\n";
    return kExitUsage;
}

}  // namespace

// Prueft den Kommandonamen, laedt die Config, verbindet und fuehrt genau
// ein Unterkommando aus; danach wird die Verbindung immer sauber
// geschlossen. Exit-Codes siehe Kopfkommentar.
int main(int argc, char** argv)
{
    if (argc < 3) return print_usage(argv[0]);

    // Unbekannte Kommandos abweisen, bevor eine Verbindung aufgebaut wird.
    const Command* command = find_command(argv[2]);
    if (command == nullptr) {
        std::cerr << "unknown command '" << argv[2] << "'\n";
        return print_usage(argv[0]);
    }

    Config config;
    try {
        config = load_config(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "config: " << e.what() << '\n';
        return kExitFailure;
    }
    log::set_level(config.logging.level);

    // Client aufbauen und verbinden — jedes Unterkommando (auch info)
    // braucht die laufende Session.
    Client client{Endpoint{config.device.host, config.device.port,
                           config.device.path, config.device.subprotocol}};
    if (auto status = configure(client, config); !status) {
        return print_error(status.error());
    }

    auto connection = client.connect();
    if (!connection) return print_error(connection.error());
    std::cerr << "connected: device=" << connection->device_id
              << " serial=" << connection->serial
              << " fw=" << connection->firmware_version << '\n';

    const int exit_code = command->run(Invocation{
        client, config, *connection, std::vector<std::string>(argv + 3, argv + argc)});

    // Verbindung sauber schliessen, dann den Exit-Code des Kommandos melden.
    client.disconnect();
    return exit_code;
}
