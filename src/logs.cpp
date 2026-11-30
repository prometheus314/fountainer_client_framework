// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des LogService: log_read/log_read_prev/log_ack_prev,
// Pagination, Log_Command.
#include "fountainer/logs.hpp"

#include <algorithm>
#include <string>

#include <fountainer/datapoints/generated.hpp>
#include <fountainer/detail/sync_wait.hpp>

namespace fountainer {

namespace {

// Uebersetzt log_batch (und die Antwort auf log_read_prev) in ein LogBatch.
// Fehlende Felder bleiben auf ihrem Default, Records, die kein Objekt sind,
// und nicht numerische Argumente werden uebersprungen. Falsch typisierte
// Felder lassen nlohmann werfen — der Aufrufer macht daraus
// MalformedMessage.
LogBatch parse_batch(const nlohmann::json& message)
{
    // Kopf: Ringzustand; "available" kommt nur bei log_read_prev.
    LogBatch batch;
    batch.boot_id = message.value("boot_id", std::uint32_t{0});
    batch.first_seq_available = message.value("first_seq_available", std::uint32_t{0});
    batch.next_seq = message.value("next_seq", std::uint32_t{0});
    batch.dropped_count = message.value("dropped_count", std::uint32_t{0});
    batch.overflow = message.value("overflow", false);
    batch.previous_boot_available = message.value("available", false);

    // Records mit den Wire-Kurznamen s/u/ev/mod/lvl/a/t.
    for (const auto& raw : message.value("records", nlohmann::json::array())) {
        if (!raw.is_object()) continue;
        LogRecord record;
        record.sequence = raw.value("s", std::uint32_t{0});
        record.uptime_ms = raw.value("u", std::uint32_t{0});
        record.event_id = raw.value("ev", std::uint16_t{0});
        record.module_id = static_cast<std::uint8_t>(raw.value("mod", 0));
        record.level = static_cast<std::uint8_t>(raw.value("lvl", 0));
        for (const auto& arg : raw.value("a", nlohmann::json::array())) {
            if (arg.is_number()) record.args.push_back(arg.get<std::int64_t>());
        }
        record.text = raw.value("t", std::string{});
        batch.records.push_back(std::move(record));
    }
    return batch;
}

}  // namespace

// Setzt die Bruecken zur Session und merkt sich den Manager als Zeiger
// (er muss den Service ueberleben). Ohne Sperre — einmalig vor der Nutzung.
void LogService::bind(SubmitFn submit, BlockingRunner runner,
                      DatapointManager& manager)
{
    submit_ = std::move(submit);
    runner_ = std::move(runner);
    manager_ = &manager;
}

// Baut den Request fuer log_read bzw. log_read_prev: since_seq und
// min_level nur, wenn gesetzt, max_records auf die Protokollgrenze 128
// gekappt. Die Antwort wird geparst; JSON-Typfehler werden zu
// MalformedMessage. Die Lambda haelt kein this.
void LogService::async_read_impl(const char* type, LogReadOptions options,
                                 BatchCompletion completion)
{
    protocol::RequestSpec spec;
    spec.type = type;
    spec.body = nlohmann::json::object();
    if (options.since_sequence > 0) spec.body["since_seq"] = options.since_sequence;
    if (options.minimum_level != LogLevel::None) {
        spec.body["min_level"] = static_cast<int>(options.minimum_level);
    }
    spec.body["max_records"] = std::min<std::uint16_t>(options.max_records, 128);
    spec.priority = protocol::OperationPriority::LogTransfer;
    // Log-Batches koennen gross sein und brauchen laenger als ein dp_read.
    spec.timeout = std::chrono::milliseconds(20000);

    submit_(std::move(spec),
            [completion = std::move(completion)](Result<nlohmann::json> response) {
                if (!response) {
                    completion(fail(response.error()));
                    return;
                }
                LogBatch batch;
                try {
                    batch = parse_batch(*response);
                } catch (const nlohmann::json::exception& e) {
                    completion(fail(protocol_error(ErrorCode::MalformedMessage,
                                                   std::string("malformed log_batch: ") +
                                                       e.what())));
                    return;
                }
                completion(std::move(batch));
            });
}

// Runtime-Log: gemeinsamer Rumpf mit Nachrichtentyp log_read.
void LogService::async_read(LogReadOptions options, BatchCompletion completion)
{
    async_read_impl("log_read", options, std::move(completion));
}

// Log des vorigen Boots: gleicher Rumpf mit log_read_prev. Ein gesetztes
// since_sequence wird auch hier als since_seq mitgesendet.
void LogService::async_read_previous(LogReadOptions options,
                                     BatchCompletion completion)
{
    async_read_impl("log_read_prev", options, std::move(completion));
}

// Sendet log_ack_prev mit der boot_id und liest "ok" aus log_ack_result.
// Fehlt das Feld, gilt ok = false; ist es kein Bool, MalformedMessage.
// Ohne eigenes Timeout (Default des Dispatchers).
void LogService::async_ack_previous(
    std::uint32_t boot_id, std::function<void(Result<LogAckResult>)> completion)
{
    protocol::RequestSpec spec;
    spec.type = "log_ack_prev";
    spec.body = {{"boot_id", boot_id}};
    spec.priority = protocol::OperationPriority::LogTransfer;

    submit_(std::move(spec),
            [completion = std::move(completion)](Result<nlohmann::json> response) {
                if (!response) {
                    completion(fail(response.error()));
                    return;
                }
                const auto it = response->find("ok");
                if (it != response->end() && !it->is_boolean()) {
                    completion(fail(protocol_error(ErrorCode::MalformedMessage,
                                                   "malformed log_ack_result: ok is not a bool")));
                    return;
                }
                completion(LogAckResult{it != response->end() && it->get<bool>()});
            });
}

// Blockierender Wrapper um async_read (sync_wait ueber den BlockingRunner;
// nicht vom IO-Thread rufen, ungebunden -> Internal).
Result<LogBatch> LogService::read(LogReadOptions options)
{
    return detail::sync_wait<LogBatch>(
        runner_, [this, options](std::function<void(Result<LogBatch>)> done) {
            async_read(options, std::move(done));
        });
}

// Blockierender Wrapper um async_read_previous.
Result<LogBatch> LogService::read_previous(LogReadOptions options)
{
    return detail::sync_wait<LogBatch>(
        runner_, [this, options](std::function<void(Result<LogBatch>)> done) {
            async_read_previous(options, std::move(done));
        });
}

// Holt das Runtime-Log seitenweise (64 Records), fortgesetzt beim letzten
// empfangenen Record; ein Timeout pro Seite wird genau einmal wiederholt.
Result<std::vector<LogRecord>> LogService::read_all(LogReadOptions options)
{
    std::vector<LogRecord> all;
    LogReadOptions page = options;
    // 64 statt der Protokollgrenze 128: der LOKALE Server liefert WS-Frames
    // ueber ~10 KB nie aus (live vermessen: 100 Records ok, 110 verschwinden
    // kommentarlos — Firmware-Befund, dem Firmware-Team gemeldet). 64 ist
    // zugleich das Firmware-Default und bleibt auch bei langen Texten unter
    // der Grenze.
    page.max_records = 64;

    for (;;) {
        auto batch = read(page);
        if (!batch && batch.error().code == ErrorCode::RequestTimeout) {
            // Ein einzelner Flash-Log-Pull kann auf dem Geraet haengen
            // (Lock-Kontention mit laufenden Flash-Schreibern) — GENAU EIN
            // Retry pro Seite, dann aufgeben (live am Devkit beobachtet).
            batch = read(page);
        }
        if (!batch) return fail(batch.error());

        for (auto& record : batch->records) all.push_back(std::move(record));

        // Fortsetzen mit dem LETZTEN EMPFANGENEN Record (§16.2): das
        // Byte-Budget kann den Batch gekuerzt haben, next_seq beschreibt nur
        // den Ring, nicht das Gelieferte.
        const auto last = batch->last_sequence();
        if (!last) break;                       // leerer Batch = fertig
        if (*last + 1 >= batch->next_seq) break; // Ring vollstaendig gelesen
        // Fortschritt erzwingen: liefert das Geraet keine hoehere Sequenz
        // als die angefragte (since_seq ignoriert, Sequenz 0, Neustart
        // mitten in der Abholung), wuerde dieselbe Seite endlos erneut
        // geholt. Lieber sichtbar scheitern als haengen.
        if (*last <= page.since_sequence) {
            return fail(protocol_error(
                ErrorCode::MalformedMessage,
                "log pagination made no progress (last sequence " +
                    std::to_string(*last) + " after since_seq " +
                    std::to_string(page.since_sequence) + ")"));
        }
        page.since_sequence = *last;
    }
    return all;
}

// Blockierender Wrapper um async_ack_previous.
Result<LogAckResult> LogService::ack_previous(std::uint32_t boot_id)
{
    return detail::sync_wait<LogAckResult>(
        runner_, [this, boot_id](std::function<void(Result<LogAckResult>)> done) {
            async_ack_previous(boot_id, std::move(done));
        });
}

// Schreibt den Kommando-Datenpunkt Log_Command synchron ueber den Manager.
// Anders als ein normaler Write wird eine Ablehnung hier zum Error
// (RemoteRejected) gemacht, mit dem ersten Geraetegrund als remote_detail —
// der Aufrufer bekommt nur Result<void> und koennte sie sonst nicht sehen.
Result<void> LogService::write_log_command(std::uint8_t value)
{
    if (manager_ == nullptr) {
        return fail(internal_error("LogService is not bound to a client"));
    }
    auto result = manager_->write(dp::Log_Command, value);
    if (!result) return fail(result.error());
    if (!result->applied()) {
        Error error = make_error(ErrorDomain::Remote, ErrorCode::RemoteRejected,
                                 "device rejected Log_Command");
        if (!result->errors.empty()) error.remote_detail = result->errors.front().reason;
        return fail(std::move(error));
    }
    return ok();
}

// Log_Command = 1 laut Firmware: Runtime-Log loeschen (destruktiv).
Result<void> LogService::clear_runtime() { return write_log_command(1); }

// Log_Command = 3 laut Firmware: gepufferte Eintraege wegschreiben.
Result<void> LogService::flush() { return write_log_command(3); }

}  // namespace fountainer
