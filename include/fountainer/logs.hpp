// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Log API (concept §16). Firmware contract (task_com_fill_log_batch):
//   log_read      {since_seq, min_level, max_records<=128}
//   log_batch     {boot_id, first_seq_available, next_seq, dropped_count,
//                  overflow, records:[{s,u,ev,mod,lvl,a[],t}]}
//   log_read_prev {min_level, max_records} -> {boot_id, available, records}
//   log_ack_prev  {boot_id} -> log_ack_result {ok}
// The byte budget (24 kB, POOR link 4 kB) can TRUNCATE a batch while next_seq
// reports the ring state; read_all() therefore continues from the sequence
// of the last record received, never blindly from next_seq (§16.2).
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

// Log level of the firmware; the numeric value goes on the wire as min_level.
// In the filter, None means "do not restrict" (the field is omitted).
enum class LogLevel : std::uint8_t { None = 0, Error, Warning, Info, Debug, Trace };

// Comments = short wire names; level is the raw wire value (like LogLevel).
struct LogRecord {
    std::uint32_t sequence = 0;      // s
    std::uint32_t uptime_ms = 0;     // u
    std::uint16_t event_id = 0;      // ev
    std::uint8_t module_id = 0;      // mod
    std::uint8_t level = 0;          // lvl
    std::vector<std::int64_t> args;  // a
    std::string text;                // t
};

// next_seq describes the device's ring, not the end of records (the batch
// may have been truncated by the byte budget).
struct LogBatch {
    std::uint32_t boot_id = 0;
    std::uint32_t first_seq_available = 0;
    std::uint32_t next_seq = 0;
    std::uint32_t dropped_count = 0;
    bool overflow = false;
    bool previous_boot_available = false;   // log_read_prev only
    std::vector<LogRecord> records;

    // Continuation point for the next page (last record received).
    [[nodiscard]] std::optional<std::uint32_t> last_sequence() const
    {
        if (records.empty()) return std::nullopt;
        return records.back().sequence;
    }
};

// ok = false also when the field is missing from the response.
struct LogAckResult {
    bool ok = false;
};

// since_sequence = last record already known; 0 omits since_seq.
struct LogReadOptions {
    std::uint32_t since_sequence = 0;
    LogLevel minimum_level = LogLevel::None;   // None = no filter
    std::uint16_t max_records = 64;            // firmware caps at 128
};

// Transport errors, timeouts and mistyped responses (MalformedMessage) come
// back as an Error. Priority LogTransfer; a log read has a 20 s timeout.
// Before bind() the synchronous methods return Internal.
class LogService {
public:
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;
    // Invoked exactly once on the IO thread.
    using BatchCompletion = std::function<void(Result<LogBatch>)>;

    // manager is needed for the Log_Command datapoint operations.
    void bind(SubmitFn submit, BlockingRunner runner, DatapointManager& manager);

    // Synchronous: do not call from the IO thread.
    Result<LogBatch> read(LogReadOptions options = {});
    // previous_boot_available shows whether the device has such a log.
    Result<LogBatch> read_previous(LogReadOptions options = {});

    // Paged with a fixed 64 records (options.max_records is ignored). A timeout
    // on a page is retried once; any other error aborts and discards what has
    // been read so far.
    Result<std::vector<LogRecord>> read_all(LogReadOptions options = {});

    Result<LogAckResult> ack_previous(std::uint32_t boot_id);

    // Log_Command datapoint (§16.4): 1 = clear_runtime (DESTRUCTIVE), 3 = flush.
    // Synchronous via the DatapointManager; a rejection by the device is an
    // Error here (Remote/RemoteRejected, reason in remote_detail).

    Result<void> clear_runtime();
    Result<void> flush();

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
