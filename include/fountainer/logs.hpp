// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Log-API (Konzept §16). Firmware-Vertrag (task_com_fill_log_batch):
//
//   log_read      {since_seq, min_level, max_records<=128}
//   log_batch     {boot_id, first_seq_available, next_seq, dropped_count,
//                  overflow, records:[{s,u,ev,mod,lvl,a[],t}]}
//   log_read_prev {min_level, max_records} -> {boot_id, available, records}
//   log_ack_prev  {boot_id} -> log_ack_result {ok}
//
// WICHTIG fuer die Pagination: das Byte-Budget (24 kB, POOR-Link 4 kB) kann
// einen Batch KUERZEN, waehrend next_seq den globalen Ringzustand nennt.
// read_all() setzt deshalb mit der Sequenz des letzten tatsaechlich
// empfangenen Records fort, nie blind mit next_seq (§16.2).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <fountainer/datapoints/manager.hpp>
#include <fountainer/detail/service_binding.hpp>
#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// Log-Stufe der Firmware; der Zahlenwert geht als min_level auf den Draht.
// None bedeutet im Filter "nicht einschraenken" (Feld wird weggelassen).
enum class LogLevel : std::uint8_t { None = 0, Error, Warning, Info, Debug, Trace };

// Ein Logeintrag des Geraets; die Kommentare nennen die Wire-Kurznamen.
// Fehlende Felder bleiben 0 bzw. leer; level ist der rohe Wire-Wert
// (Zahlenwerte wie LogLevel).
struct LogRecord {
    std::uint32_t sequence = 0;      // s
    std::uint32_t uptime_ms = 0;     // u
    std::uint16_t event_id = 0;      // ev
    std::uint8_t module_id = 0;      // mod
    std::uint8_t level = 0;          // lvl
    std::vector<std::int64_t> args;  // a
    std::string text;                // t
};

// Eine Seite Logeintraege (log_batch) samt Ringzustand. Achtung: next_seq
// beschreibt den Ring des Geraets, nicht das Ende von records — der Batch
// kann durch das Byte-Budget gekuerzt sein.
struct LogBatch {
    std::uint32_t boot_id = 0;
    std::uint32_t first_seq_available = 0;
    std::uint32_t next_seq = 0;
    std::uint32_t dropped_count = 0;
    bool overflow = false;
    bool previous_boot_available = false;   // nur log_read_prev
    std::vector<LogRecord> records;

    // Fortsetzungspunkt fuer die naechste Seite (letzter empfangener Record).
    [[nodiscard]] std::optional<std::uint32_t> last_sequence() const
    {
        if (records.empty()) return std::nullopt;
        return records.back().sequence;
    }
};

// Antwort auf log_ack_prev (log_ack_result). ok = false auch dann, wenn das
// Feld in der Antwort fehlt.
struct LogAckResult {
    bool ok = false;
};

// Filter und Seitengroesse eines Log-Reads. since_sequence ist die Sequenz
// des letzten bereits bekannten Records; bei 0 wird since_seq weggelassen.
struct LogReadOptions {
    std::uint32_t since_sequence = 0;
    LogLevel minimum_level = LogLevel::None;   // None = kein Filter
    std::uint16_t max_records = 64;            // Firmware kappt bei 128
};

// Zugriff auf Runtime-Log und Log des vorigen Boots. Transportfehler,
// Timeout und falsch typisierte Antworten (MalformedMessage) kommen als
// Error. Alle Requests laufen mit Prioritaet LogTransfer; ein Log-Read hat
// 20 s Timeout. Vor bind() liefern die synchronen Methoden Internal, die
// async_-Varianten duerfen dann nicht gerufen werden.
class LogService {
public:
    // Bruecke zur Session bzw. zum IO-Thread (siehe service_binding.hpp).
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;
    // Wird genau einmal auf dem IO-Thread gerufen.
    using BatchCompletion = std::function<void(Result<LogBatch>)>;

    // manager wird fuer die Log_Command-Datenpunkt-Operationen gebraucht.
    void bind(SubmitFn submit, BlockingRunner runner, DatapointManager& manager);

    // --- synchron (nicht vom IO-Thread) ---
    // Eine Seite des Runtime-Logs (log_read). max_records wird auf 128
    // gekappt.
    Result<LogBatch> read(LogReadOptions options = {});
    // Eine Seite aus dem Log des vorigen Boots (log_read_prev);
    // previous_boot_available zeigt, ob das Geraet ein solches Log hat.
    Result<LogBatch> read_previous(LogReadOptions options = {});

    // Paginierte Komplettabholung des Runtime-Logs.
    // Liest seitenweise mit festen 64 Records (options.max_records wird
    // ignoriert) ab options.since_sequence, bis ein Batch leer ist oder der
    // Ring erreicht wurde. Ein Timeout pro Seite wird einmal wiederholt; jeder
    // andere Fehler bricht ab und verwirft das bisher Gelesene.
    Result<std::vector<LogRecord>> read_all(LogReadOptions options = {});

    // Quittiert das Log des vorigen Boots mit dessen boot_id (log_ack_prev).
    Result<LogAckResult> ack_previous(std::uint32_t boot_id);

    // Log_Command-Datenpunkt, semantisch benannt (Konzept §16.4):
    //   1 = clear_runtime (DESTRUKTIV), 2 = ack previous, 3 = flush.
    // Beide schreiben synchron ueber den DatapointManager. Lehnt das Geraet
    // den Write ab, ist das hier ein Error (Remote/RemoteRejected, Grund in
    // remote_detail) und kein applied() == false.

    // Loescht das Runtime-Log des Geraets (Log_Command = 1, DESTRUKTIV).
    Result<void> clear_runtime();
    // Laesst das Geraet gepufferte Eintraege wegschreiben (Log_Command = 3).
    Result<void> flush();

    // --- asynchron ---
    // Gegenstuecke zu read()/read_previous()/ack_previous(); die Completion
    // kommt genau einmal auf dem IO-Thread.

    // Eine Seite des Runtime-Logs (log_read).
    void async_read(LogReadOptions options, BatchCompletion completion);
    // Eine Seite aus dem Log des vorigen Boots (log_read_prev).
    void async_read_previous(LogReadOptions options, BatchCompletion completion);
    // Quittiert das Log des vorigen Boots (log_ack_prev).
    void async_ack_previous(std::uint32_t boot_id,
                            std::function<void(Result<LogAckResult>)> completion);

private:
    // Gemeinsamer Rumpf von log_read/log_read_prev (type = Nachrichtentyp).
    void async_read_impl(const char* type, LogReadOptions options,
                         BatchCompletion completion);
    // Schreibt value auf den Datenpunkt Log_Command.
    Result<void> write_log_command(std::uint8_t value);

    SubmitFn submit_;
    BlockingRunner runner_;
    DatapointManager* manager_ = nullptr;
};

}  // namespace fountainer
