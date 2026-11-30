// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Fake-Transport fuer Client-Tests ohne Netz: FakeDialer/FakeTransport
// implementieren ITransportDialer/ITextTransport, FakeDevice spielt die
// Geraeterolle (hello -> Proof -> dp_read/dp_write/command-Antworten).
// Alle Protokoll-Callbacks laufen ueber die PostFn des Clients auf dessen
// IO-Thread; die Testseite beobachtet ueber Mutex/CV.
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
// Monotone Uhr fuer Wartezeiten und Waehlzeitpunkte der Fakes.
using Clock = std::chrono::steady_clock;

// In-Memory-Transport: Frames des Clients gehen an den on_frame-Hook (das
// FakeDevice); Frames der Gegenstelle werden ueber post auf dem IO-Thread
// zugestellt. Startet geschlossen, der FakeDialer oeffnet ihn mit mark_open().
class FakeTransport final : public transport::ITextTransport,
                            public std::enable_shared_from_this<FakeTransport> {
public:
    // post reiht Callbacks auf dem IO-Thread des Clients ein.
    explicit FakeTransport(transport::PostFn post) : post_(std::move(post)) {}

    // --- ITextTransport (IO-Thread) ---
    // Nimmt einen Frame des Clients an: Completion mit ok, danach der
    // on_frame-Hook mit dem geparsten JSON. Auf geschlossenem Transport gibt
    // es nur die Completion mit Disconnected.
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

    // Schliessen durch den Client: merkt Code und Grund fuer close_code()
    // und meldet den Close-Handler asynchron. Ein zweiter Aufruf (oder einer
    // nach drop()) bleibt wirkungslos.
    void close(std::uint16_t code, std::string reason) override
    {
        {
            std::lock_guard lock(mutex_);
            if (!open_) return;
            open_ = false;
            close_code_ = {code, reason};
        }
        // Wie Beast: der Close-Handler kommt asynchron, genau einmal.
        post_([self = shared_from_this()] {
            if (self->close_handler_) self->close_handler_(disconnected_error("closed by client"));
        });
    }

    // Empfaenger fuer zugestellte Frames (setzt die Session).
    void set_receive_handler(ReceiveHandler handler) override { receive_handler_ = std::move(handler); }
    // Empfaenger fuer das Verbindungsende durch close() oder drop().
    void set_close_handler(CloseHandler handler) override { close_handler_ = std::move(handler); }
    // Offen von mark_open() bis close()/drop(); von jedem Thread abfragbar.
    [[nodiscard]] bool is_open() const noexcept override
    {
        std::lock_guard lock(mutex_);
        return open_;
    }

    // --- Geraeteseite (beliebiger Thread) ---
    // Stellt dem Client eine JSON-Nachricht als Textframe zu.
    void deliver(json message) { deliver_raw(message.dump()); }
    // Stellt einen rohen Frame zu (auch ungueltiges JSON moeglich): auf dem
    // IO-Thread und nur, wenn der Transport dann noch offen ist.
    void deliver_raw(std::string frame)
    {
        post_([self = shared_from_this(), frame = std::move(frame)] {
            if (self->is_open() && self->receive_handler_) self->receive_handler_(frame);
        });
    }

    // Gegenstelle trennt (Half-Open, Reset, Geraet rebootet).
    // Der Close-Handler erhaelt asynchron den uebergebenen Fehler; auf einem
    // schon geschlossenen Transport passiert nichts.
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

    // Code und Grund, mit denen der Client geschlossen hat; leer, solange
    // er nicht selbst geschlossen hat (auch nach einem drop()).
    std::optional<std::pair<std::uint16_t, std::string>> close_code() const
    {
        std::lock_guard lock(mutex_);
        return close_code_;
    }
    // Oeffnet den Transport; ruft der FakeDialer nach erfolgreichem Waehlen.
    void mark_open() { std::lock_guard lock(mutex_); open_ = true; }

    // Hook, synchron auf dem IO-Thread pro gesendetem Frame (FakeDevice).
    std::function<void(const json&)> on_frame;

private:
    transport::PostFn post_;
    // Schuetzt open_ und close_code_.
    mutable std::mutex mutex_;
    bool open_ = false;
    // Nur nach close() durch den Client gesetzt.
    std::optional<std::pair<std::uint16_t, std::string>> close_code_;
    // Handler werden ohne Lock gesetzt und nur auf dem IO-Thread gerufen.
    ReceiveHandler receive_handler_;
    CloseHandler close_handler_;
};

// Geraeterolle (Fountain-DEVICE) ueber einem FakeTransport. Antwortet
// asynchron (post), damit die Session nie reentrant gerufen wird.
class FakeDevice {
public:
    // Identitaet, Schluessel und Verhaltensschalter des simulierten Geraets.
    struct Options {
        std::string device_id = "esp32-test";
        std::string fw_version = "9.9.9";
        std::string hw_rev = "0.10.0";
        // HMAC-Schluessel, mit dem das Geraet seine Nachrichten signiert.
        std::vector<std::uint8_t> key = std::vector<std::uint8_t>(32, 0x42);
        // Schluessel-ID, die das hello in auth_kids anbietet.
        std::string kid = "1";
        bool send_hello = true;          // false: Handshake-Timeout provozieren
        bool answer_requests = true;     // false: Request-Timeouts provozieren
        // true: jedes dp_write mit "rejected"/out_of_range beantworten.
        bool reject_writes = false;
        std::map<std::string, json> values;   // Werte fuer dp_read
    };

    // Haengt sich als on_frame-Hook an den Transport und reagiert damit auf
    // jeden Frame, den der Client sendet.
    FakeDevice(std::shared_ptr<FakeTransport> transport, Options options)
        : transport_(std::move(transport)), options_(std::move(options))
    {
        transport_->on_frame = [this](const json& frame) { on_controller_frame(frame); };
    }

    // Eroeffnet den Handshake mit dem hello (entfaellt bei send_hello = false).
    void start()
    {
        if (options_.send_hello) transport_->deliver(hello());
    }

    // hello des Geraets: Identitaet, Versionen, angebotenes Auth-Schema mit
    // kid und der client_nonce fuer den Auth-Kontext.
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

    // Unaufgefordert senden (Heartbeat, dp_report, Alert ...).
    void push(std::string_view type, json body)
    {
        transport_->deliver(protocol::build_message(type, std::move(body), "", "", 2000));
    }
    // Alle bisher vom Client empfangenen Frames.
    std::vector<json> received() const
    {
        std::lock_guard lock(mutex_);
        return received_;
    }
    // true, sobald der Client den Proof mit ota_none oder ota_available
    // beantwortet hat, der Handshake aus Geraetesicht also abgeschlossen ist.
    bool running() const { std::lock_guard lock(mutex_); return running_; }

    // Erlaubt dem Test, Verhalten und Werte nachtraeglich zu aendern.
    Options& options() { return options_; }

private:
    // Reaktion auf einen Frame des Clients (laeuft auf dem IO-Thread):
    // Handshake-Schritte zuerst, danach Antworten auf dp_read, dp_write,
    // command und die Log-Requests, jeweils mit in_reply_to = msg_id.
    void on_controller_frame(const json& frame)
    {
        {
            std::lock_guard lock(mutex_);
            received_.push_back(frame);
        }
        const std::string type = frame.value("type", "");
        // Angenommenes hello_ack: Auth-Kontext aus den Nonces bilden und
        // einen signierten ota_check als Proof senden.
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
        // Antwort auf den Proof: Handshake fertig.
        if (type == "ota_none" || type == "ota_available") {
            std::lock_guard lock(mutex_);
            running_ = true;
            return;
        }
        if (!options_.answer_requests) return;
        const std::string msg_id = frame.value("msg_id", "");
        // dp_read: gesetzter Wert aus options_.values, sonst ein Default
        // nach Katalogtyp; im Katalog unbekannte Namen fehlen im dp_report.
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
        // dp_write: entweder alles uebernehmen (readback, Werte merken) oder
        // bei reject_writes alles mit out_of_range ablehnen.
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
        // command: immer "applied".
        if (type == "command") {
            transport_->deliver(protocol::build_message(
                "command_result", {{"command", frame.value("command", "")}, {"status", "applied"}}, "", msg_id, 2000));
            return;
        }
        // Log-Anfragen: immer ein leerer Batch.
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

    // Typgerechter Platzhalterwert fuer Datenpunkte ohne gesetzten Wert
    // (U64 als 16-stelliger Hex-String, wie auf der Leitung).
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
    // Fester Base64-Nonce, den das Geraet im hello mitschickt.
    std::string client_nonce_ = "Q0xJRU5UX05PTkNFXzEyMzQ1Ng==";
    // Ab dem hello_ack gueltig; Grundlage aller Signaturen des Geraets.
    protocol::AuthContext ctx_{};
    // Sequenzzaehler der signierten Nachrichten des Geraets.
    std::int64_t c2s_seq_ = 0;
    // Schuetzt received_ und running_.
    mutable std::mutex mutex_;
    std::vector<json> received_;
    bool running_ = false;
};

// Dialer: pro Verbindungsrunde ein Versuch; Erfolg oder skriptierter Fehler.
class FakeDialer final : public transport::ITransportDialer,
                         public std::enable_shared_from_this<FakeDialer> {
public:
    // Wird nach erfolgreichem Oeffnen mit dem neuen Transport gerufen.
    using OnOpen = std::function<void(std::shared_ptr<FakeTransport>)>;

    // Mit gesetztem failure scheitert der Versuch mit genau diesem Fehler.
    FakeDialer(transport::PostFn post, std::optional<Error> failure, OnOpen on_open)
        : post_(std::move(post)), failure_(std::move(failure)), on_open_(std::move(on_open)) {}

    // Schliesst den Versuch asynchron ab: mit dem skriptierten Fehler oder
    // einem frisch geoeffneten FakeTransport (danach on_open). Wurde vorher
    // cancel() gerufen, passiert nichts mehr.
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

    // Bricht einen noch offenen Versuch synchron mit Cancelled ab.
    void cancel() override
    {
        if (auto done = std::exchange(completion_, nullptr)) done(fail(cancelled_error("dial")));
    }

private:
    transport::PostFn post_;
    std::optional<Error> failure_;
    OnOpen on_open_;
    // Leer, sobald der Versuch abgeschlossen oder abgebrochen ist.
    OpenCompletion completion_;
};

// Das "Netz" eines Tests: Verbindungsversuche, deren Transporte und Geraete.
class FakeNetwork {
public:
    // Optionen fuer jedes neue Geraet, sofern per_attempt nichts anderes sagt.
    FakeDevice::Options device_options;
    // Pro Versuch optional ein Fehler; leer = Erfolg. Danach immer Erfolg.
    std::deque<std::optional<Error>> script;
    // Geraeteoptionen pro Versuch (z. B. zweite Verbindung mit falscher ID).
    // Der Schluessel zaehlt alle Waehlversuche ab 0, auch gescheiterte.
    std::map<std::size_t, FakeDevice::Options> per_attempt;

    // DialerFactory fuer den Client: zaehlt jeden Waehlversuch, verbraucht
    // dafuer einen Skripteintrag und setzt bei Erfolg ein FakeDevice auf den
    // neuen Transport, das sofort mit dem hello beginnt.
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

    // Zahl aller bisherigen Waehlversuche (erfolgreich oder nicht).
    std::size_t dial_count() const { std::lock_guard lock(mutex_); return dial_times_.size(); }
    // Zeitpunkte aller Waehlversuche, z. B. zum Messen der Abstaende.
    std::vector<Clock::time_point> dial_times() const { std::lock_guard lock(mutex_); return dial_times_; }

    // Transport der index-ten ERFOLGREICHEN Verbindung (nicht des index-ten
    // Versuchs); nullptr, solange es sie nicht gibt.
    std::shared_ptr<FakeTransport> transport(std::size_t index) const
    {
        std::lock_guard lock(mutex_);
        return index < transports_.size() ? transports_[index] : nullptr;
    }
    // Transport der juengsten erfolgreichen Verbindung oder nullptr.
    std::shared_ptr<FakeTransport> current_transport() const
    {
        std::lock_guard lock(mutex_);
        return transports_.empty() ? nullptr : transports_.back();
    }
    // Geraet der juengsten erfolgreichen Verbindung oder nullptr.
    std::shared_ptr<FakeDevice> current_device() const
    {
        std::lock_guard lock(mutex_);
        return devices_.empty() ? nullptr : devices_.back();
    }

    // Wartet, bis mindestens count Waehlversuche begonnen wurden.
    bool wait_dials(std::size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] { return dial_times_.size() >= count; });
    }
    // Wartet, bis mindestens count Verbindungen erfolgreich geoeffnet sind.
    bool wait_transports(std::size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] { return transports_.size() >= count; });
    }

private:
    // Schuetzt die drei Listen und das Entnehmen aus script.
    mutable std::mutex mutex_;
    // Signalisiert neue Waehlversuche und neue Transporte.
    std::condition_variable cv_;
    // Ein Eintrag pro Waehlversuch; transports_/devices_ nur fuer Erfolge.
    std::vector<Clock::time_point> dial_times_;
    std::vector<std::shared_ptr<FakeTransport>> transports_;
    std::vector<std::shared_ptr<FakeDevice>> devices_;
};

// Pollt ein Praedikat bis zum Timeout (fuer Zustandswechsel des Clients).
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
