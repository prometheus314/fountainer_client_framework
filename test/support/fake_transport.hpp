// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Fake transport for client tests without a network; FakeDevice plays the device role.
// All protocol callbacks run via the client's PostFn on its IO thread;
// the test side observes via mutex/CV.
#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/protocol/auth.hpp>
#include <fountainer/protocol/envelope.hpp>
#include <fountainer/transport/text_transport.hpp>

namespace fountainer::test {

using nlohmann::json;
using Clock = std::chrono::steady_clock;

// In-memory transport: the client's frames go to the on_frame hook (the
// FakeDevice); the peer's frames are delivered via post on the IO thread.
// Starts closed, the FakeDialer opens it with mark_open().
class FakeTransport final : public transport::ITextTransport,
                            public std::enable_shared_from_this<FakeTransport> {
public:
    explicit FakeTransport(transport::PostFn post) : post_(std::move(post)) {}

    // --- ITextTransport (IO thread) ---
    // Completion with ok, then the on_frame hook; when closed only Disconnected.
    void async_send(std::string frame, SendCompletion completion) override
    {
        json parsed = json::parse(frame, nullptr, false);
        if (!is_open()) {
            if (completion) completion(fail(disconnected_error("send")));
            return;
        }
        if (completion) completion(ok());
        if (on_frame) on_frame(parsed);
    }

    // Remembers code and reason for close_code(); a second call has no effect.
    void close(std::uint16_t code, std::string reason) override
    {
        {
            std::lock_guard lock(mutex_);
            if (!open_) return;
            open_ = false;
            close_code_ = {code, reason};
        }
        // Like Beast: the close handler arrives asynchronously, exactly once.
        post_([self = shared_from_this()] {
            if (self->close_handler_) self->close_handler_(disconnected_error("closed by client"));
        });
    }

    void set_receive_handler(ReceiveHandler handler) override { receive_handler_ = std::move(handler); }
    void set_close_handler(CloseHandler handler) override { close_handler_ = std::move(handler); }
    [[nodiscard]] bool is_open() const noexcept override
    {
        std::lock_guard lock(mutex_);
        return open_;
    }

    // --- Device side (any thread) ---
    void deliver(json message) { deliver_raw(message.dump()); }
    // Raw frame (invalid JSON too): only if the transport is still open by then.
    void deliver_raw(std::string frame)
    {
        post_([self = shared_from_this(), frame = std::move(frame)] {
            if (self->is_open() && self->receive_handler_) self->receive_handler_(frame);
        });
    }

    // Peer disconnects (half-open, reset, device reboots).
    void drop(Error error = disconnected_error("peer closed"))
    {
        {
            std::lock_guard lock(mutex_);
            if (!open_) return;
            open_ = false;
        }
        post_([self = shared_from_this(), error] {
            if (self->close_handler_) self->close_handler_(error);
        });
    }

    // Only set if the client itself closed (not after drop()).
    std::optional<std::pair<std::uint16_t, std::string>> close_code() const
    {
        std::lock_guard lock(mutex_);
        return close_code_;
    }
    void mark_open() { std::lock_guard lock(mutex_); open_ = true; }

    // Hook, synchronous on the IO thread per sent frame (FakeDevice).
    std::function<void(const json&)> on_frame;

private:
    transport::PostFn post_;
    mutable std::mutex mutex_;
    bool open_ = false;
    std::optional<std::pair<std::uint16_t, std::string>> close_code_;
    // Handlers are set without a lock and only called on the IO thread.
    ReceiveHandler receive_handler_;
    CloseHandler close_handler_;
};

// Device role (Fountain DEVICE) on top of a FakeTransport. Responds
// asynchronously (post) so that the session is never called reentrantly.
class FakeDevice {
public:
    struct Options {
        std::string device_id = "esp32-test";
        std::string fw_version = "9.9.9";
        std::string hw_rev = "0.10.0";
        std::vector<std::uint8_t> key = std::vector<std::uint8_t>(32, 0x42);
        std::string kid = "1";
        bool send_hello = true;          // false: provoke a handshake timeout
        bool answer_requests = true;     // false: provoke request timeouts
        // true: answer every dp_write with "rejected"/out_of_range.
        bool reject_writes = false;
        std::map<std::string, json> values;   // values for dp_read
    };

    FakeDevice(std::shared_ptr<FakeTransport> transport, Options options)
        : transport_(std::move(transport)), options_(std::move(options))
    {
        transport_->on_frame = [this](const json& frame) { on_controller_frame(frame); };
    }

    void start()
    {
        if (options_.send_hello) transport_->deliver(hello());
    }

    json hello() const
    {
        return protocol::build_message(
            "hello",
            {{"device_id", options_.device_id}, {"protocol_version", 2},
             {"fw_version", options_.fw_version}, {"hw_rev", options_.hw_rev},
             {"boot_reason", "power_on"}, {"auth_schemes", {"hmac-sha256"}},
             {"auth_kids", {options_.kid}}, {"client_nonce", client_nonce_}},
            "hello-1", "", 1000);
    }

    // Send unsolicited (heartbeat, dp_report, alert ...).
    void push(std::string_view type, json body)
    {
        transport_->deliver(protocol::build_message(type, std::move(body), "", "", 2000));
    }
    std::vector<json> received() const
    {
        std::lock_guard lock(mutex_);
        return received_;
    }
    // true once the client has answered the proof (handshake done).
    bool running() const { std::lock_guard lock(mutex_); return running_; }

    Options& options() { return options_; }

private:
    // Runs on the IO thread; responses carry in_reply_to = msg_id.
    void on_controller_frame(const json& frame)
    {
        {
            std::lock_guard lock(mutex_);
            received_.push_back(frame);
        }
        const std::string type = frame.value("type", "");
        // Accepted hello_ack: send a signed ota_check as proof.
        if (type == "hello_ack") {
            if (!frame.value("accepted", false)) return;
            ctx_ = protocol::AuthContext{options_.key, frame.value("auth_kid", "1"),
                                         options_.device_id,
                                         frame.value("server_nonce", ""), client_nonce_};
            json proof = protocol::build_message(
                "ota_check", {{"current_version", options_.fw_version}, {"hw_rev", options_.hw_rev}},
                "chk-1", "", 1500);
            protocol::sign(proof, ctx_, ++c2s_seq_, protocol::Direction::C2s);
            transport_->deliver(proof);
            return;
        }
        // Response to the proof: handshake done.
        if (type == "ota_none" || type == "ota_available") {
            std::lock_guard lock(mutex_);
            running_ = true;
            return;
        }
        if (!options_.answer_requests) return;
        const std::string msg_id = frame.value("msg_id", "");
        // dp_read: the value set in options_.values, else a default by
        // catalog type; names unknown to the catalog are missing from the dp_report.
        if (type == "dp_read") {
            json dp = json::object();
            for (const auto& name : frame.value("names", json::array())) {
                const std::string key = name.get<std::string>();
                const auto it = options_.values.find(key);
                if (it != options_.values.end()) { dp[key] = it->second; continue; }
                if (const auto* d = catalog::find(key)) dp[key] = default_for(*d);
            }
            transport_->deliver(protocol::build_message("dp_report", {{"dp", dp}}, "", msg_id, 2000));
            return;
        }
        // dp_write: accept everything or, with reject_writes, reject everything.
        if (type == "dp_write") {
            json body = {{"status", options_.reject_writes ? "rejected" : "applied"}};
            const json dp = frame.value("dp", json::object());
            if (options_.reject_writes) {
                body["errors"] = json::object();
                for (const auto& [k, v] : dp.items()) body["errors"][k] = "out_of_range";
            } else {
                body["readback"] = dp;
                for (const auto& [k, v] : dp.items()) options_.values[k] = v;
            }
            transport_->deliver(protocol::build_message("dp_write_result", body, "", msg_id, 2000));
            return;
        }
        // command: always "applied".
        if (type == "command") {
            transport_->deliver(protocol::build_message(
                "command_result", {{"command", frame.value("command", "")}, {"status", "applied"}}, "", msg_id, 2000));
            return;
        }
        // Log requests: always an empty batch.
        if (type == "log_read" || type == "log_read_prev") {
            transport_->deliver(protocol::build_message(
                "log_batch",
                {{"boot_id", 11}, {"first_seq_available", 1}, {"next_seq", 1}, {"dropped_count", 0},
                 {"overflow", false}, {"records", json::array()}},
                "", msg_id, 2000));
            return;
        }
        if (type == "log_ack_prev") {
            transport_->deliver(protocol::build_message("log_ack_result", {{"ok", true}}, "", msg_id, 2000));
            return;
        }
    }

    // Placeholder value by catalog type (U64 as a hex string, as on the wire).
    static json default_for(const DatapointDescriptor& d)
    {
        switch (d.type) {
        case DatapointType::Bool: return false;
        case DatapointType::Str:  return "";
        case DatapointType::U64:  return "0000000000000001";
        case DatapointType::F32:  return 0.0;
        default:                  return 0;
        }
    }

    std::shared_ptr<FakeTransport> transport_;
    Options options_;
    std::string client_nonce_ = "Q0xJRU5UX05PTkNFXzEyMzQ1Ng==";
    protocol::AuthContext ctx_{};
    std::int64_t c2s_seq_ = 0;
    mutable std::mutex mutex_;
    std::vector<json> received_;
    bool running_ = false;
};

// Dialer: one attempt per connection round; success or a scripted error.
class FakeDialer final : public transport::ITransportDialer,
                         public std::enable_shared_from_this<FakeDialer> {
public:
    using OnOpen = std::function<void(std::shared_ptr<FakeTransport>)>;

    FakeDialer(transport::PostFn post, std::optional<Error> failure, OnOpen on_open)
        : post_(std::move(post)), failure_(std::move(failure)), on_open_(std::move(on_open)) {}

    // Asynchronous: scripted error or a freshly opened FakeTransport; after
    // cancel() nothing happens any more.
    void async_open(OpenCompletion completion) override
    {
        completion_ = std::move(completion);
        post_([self = shared_from_this()] {
            if (!self->completion_) return;
            auto done = std::exchange(self->completion_, nullptr);
            if (self->failure_) { done(fail(*self->failure_)); return; }
            auto transport = std::make_shared<FakeTransport>(self->post_);
            transport->mark_open();
            done(Result<transport::TransportPtr>(transport));
            if (self->on_open_) self->on_open_(transport);
        });
    }

    void cancel() override
    {
        if (auto done = std::exchange(completion_, nullptr)) done(fail(cancelled_error("dial")));
    }

private:
    transport::PostFn post_;
    std::optional<Error> failure_;
    OnOpen on_open_;
    OpenCompletion completion_;
};

// The "network" of a test: connection attempts, their transports and devices.
class FakeNetwork {
public:
    FakeDevice::Options device_options;
    // Optionally one error per attempt; empty = success. After that always success.
    std::deque<std::optional<Error>> script;
    // Device options per attempt (e.g. second connection with a wrong ID).
    // The key counts all dial attempts from 0, including failed ones.
    std::map<std::size_t, FakeDevice::Options> per_attempt;

    // Counts every dial attempt, consumes one script entry and on success puts
    // a FakeDevice on the transport that immediately starts with the hello.
    transport::DialerFactory factory()
    {
        return [this](transport::PostFn post) -> std::shared_ptr<transport::ITransportDialer> {
            std::optional<Error> failure;
            std::size_t attempt;
            {
                std::lock_guard lock(mutex_);
                attempt = dial_times_.size();
                dial_times_.push_back(Clock::now());
                if (!script.empty()) { failure = script.front(); script.pop_front(); }
            }
            cv_.notify_all();
            return std::make_shared<FakeDialer>(
                post, failure, [this, attempt](std::shared_ptr<FakeTransport> transport) {
                    auto options = device_options;
                    if (const auto it = per_attempt.find(attempt); it != per_attempt.end()) options = it->second;
                    auto device = std::make_shared<FakeDevice>(transport, options);
                    {
                        std::lock_guard lock(mutex_);
                        transports_.push_back(transport);
                        devices_.push_back(device);
                    }
                    cv_.notify_all();
                    device->start();
                });
        };
    }

    std::size_t dial_count() const { std::lock_guard lock(mutex_); return dial_times_.size(); }
    std::vector<Clock::time_point> dial_times() const { std::lock_guard lock(mutex_); return dial_times_; }

    // Transport of the index-th SUCCESSFUL connection (not of the index-th
    // attempt); nullptr as long as it does not exist.
    std::shared_ptr<FakeTransport> transport(std::size_t index) const
    {
        std::lock_guard lock(mutex_);
        return index < transports_.size() ? transports_[index] : nullptr;
    }
    std::shared_ptr<FakeTransport> current_transport() const
    {
        std::lock_guard lock(mutex_);
        return transports_.empty() ? nullptr : transports_.back();
    }
    std::shared_ptr<FakeDevice> current_device() const
    {
        std::lock_guard lock(mutex_);
        return devices_.empty() ? nullptr : devices_.back();
    }

    bool wait_dials(std::size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] { return dial_times_.size() >= count; });
    }
    bool wait_transports(std::size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] { return transports_.size() >= count; });
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    // One entry per dial attempt; transports_/devices_ only for successes.
    std::vector<Clock::time_point> dial_times_;
    std::vector<std::shared_ptr<FakeTransport>> transports_;
    std::vector<std::shared_ptr<FakeDevice>> devices_;
};

// Polls a predicate until the timeout (for state changes of the client).
template <typename Predicate>
bool eventually(Predicate&& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(5),
                std::chrono::milliseconds step = std::chrono::milliseconds(5))
{
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(step);
    }
    return predicate();
}

}  // namespace fountainer::test
