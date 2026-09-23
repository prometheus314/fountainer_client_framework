// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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
#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

enum class LogLevel : std::uint8_t { None = 0, Error, Warning, Info, Debug, Trace };

struct LogRecord {
    std::uint32_t sequence = 0;      // s
    std::uint32_t uptime_ms = 0;     // u
    std::uint16_t event_id = 0;      // ev
    std::uint8_t module_id = 0;      // mod
    std::uint8_t level = 0;          // lvl
    std::vector<std::int64_t> args;  // a
    std::string text;                // t
};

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

struct LogAckResult {
    bool ok = false;
};

struct LogReadOptions {
    std::uint32_t since_sequence = 0;
    LogLevel minimum_level = LogLevel::None;   // None = kein Filter
    std::uint16_t max_records = 64;            // Firmware kappt bei 128
};

class LogService {
public:
    using SubmitFn =
        std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;
    using BlockingRunner = std::function<Status(std::function<void()>)>;
    using BatchCompletion = std::function<void(Result<LogBatch>)>;

    // manager wird fuer die Log_Command-Datenpunkt-Operationen gebraucht.
    void bind(SubmitFn submit, BlockingRunner runner, DatapointManager& manager);

    // --- synchron (nicht vom IO-Thread) ---
    Result<LogBatch> read(LogReadOptions options = {});
    Result<LogBatch> read_previous(LogReadOptions options = {});

    // Paginierte Komplettabholung des Runtime-Logs.
    Result<std::vector<LogRecord>> read_all(LogReadOptions options = {});

    Result<LogAckResult> ack_previous(std::uint32_t boot_id);

    // Log_Command-Datenpunkt, semantisch benannt (Konzept §16.4):
    //   1 = clear_runtime (DESTRUKTIV), 2 = ack previous, 3 = flush.
    Result<void> clear_runtime();
    Result<void> flush();

    // --- asynchron ---
    void async_read(LogReadOptions options, BatchCompletion completion);
    void async_read_previous(LogReadOptions options, BatchCompletion completion);
    void async_ack_previous(std::uint32_t boot_id,
                            std::function<void(Result<LogAckResult>)> completion);

private:
    void async_read_impl(const char* type, LogReadOptions options,
                         BatchCompletion completion);
    Result<void> write_log_command(std::uint8_t value);

    SubmitFn submit_;
    BlockingRunner runner_;
    DatapointManager* manager_ = nullptr;
};

}  // namespace fountainer
