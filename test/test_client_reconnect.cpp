// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Client facade end-to-end via FakeTransport/FakeDevice (without a network):
// connect()/Ready, reconnect backoff, timeouts, poller resync, shutdown.
#include <catch2/catch_test_macros.hpp>

// Designated initializers with default members are intentional here.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <future>
#include <thread>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

#include "support/fake_transport.hpp"

using namespace fountainer;
using namespace fountainer::test;
using namespace std::chrono_literals;

namespace {

// HMAC key (32 x 0x42) as hex; identical to the FakeDevice's default key
// so that the handshake proof can be verified.
constexpr const char* kKeyHex = "4242424242424242424242424242424242424242424242424242424242424242";

// Client on top of the FakeNetwork that records all state changes; expects
// the device ID "esp32-test" (the FakeDevice's default).
struct ClientHarness {
    FakeNetwork net;
    std::vector<ConnectionStateChange> states;
    std::mutex states_mutex;
    std::optional<Client> client;
    Subscription state_token;

    // The state callback runs on the IO thread, hence the mutex.
    explicit ClientHarness(ClientOptions options = quick_options(), std::string expected = "esp32-test")
    {
        auto built = Client::builder(Endpoint{"fake"})
                         .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                         .with_expected_device(std::move(expected))
                         .with_options(options)
                         .with_transport_factory(net.factory())
                         .build();
        REQUIRE(built.has_value());
        client.emplace(std::move(*built));
        state_token = client->events().on_connection_state([this](const ConnectionStateChange& c) {
            std::lock_guard lock(states_mutex);
            states.push_back(c);
        });
    }

    // Test-friendly short times: backoff 1 s .. 4 s, auth delay 2 s, 2 s timeouts;
    // no jitter so that intervals are measurable.
    static ClientOptions quick_options()
    {
        ClientOptions options;
        options.reconnect.initial_delay = 1s;
        options.reconnect.max_delay = 4s;
        options.reconnect.authentication_delay = 2s;
        options.reconnect.jitter = false;
        options.handshake_timeout = 2000ms;
        options.default_request_timeout = 2000ms;
        return options;
    }

    std::vector<ClientState> state_sequence()
    {
        std::lock_guard lock(states_mutex);
        std::vector<ClientState> out;
        for (const auto& s : states) out.push_back(s.current);
        return out;
    }
    // Most recent change into the given state (including cause/info).
    std::optional<ConnectionStateChange> last_change_to(ClientState state)
    {
        std::lock_guard lock(states_mutex);
        for (auto it = states.rbegin(); it != states.rend(); ++it)
            if (it->current == state) return *it;
        return std::nullopt;
    }

    Result<ConnectionInfo> connect_ready()
    {
        auto info = client->connect();
        REQUIRE(info.has_value());
        REQUIRE(client->ready());
        return info;
    }

    static double seconds_between(Clock::time_point a, Clock::time_point b)
    {
        return std::chrono::duration<double>(b - a).count();
    }
};

}  // namespace

TEST_CASE("ReconnectPolicy::next_delay doubles up to max and keeps auth fixed")
{
    ReconnectPolicy policy;
    CHECK(policy.next_delay(0s, false) == 1s);
    CHECK(policy.next_delay(1s, false) == 2s);
    CHECK(policy.next_delay(2s, false) == 4s);
    CHECK(policy.next_delay(32s, false) == 60s);
    CHECK(policy.next_delay(60s, false) == 60s);
    CHECK(policy.next_delay(0s, true) == 300s);
    CHECK(policy.next_delay(16s, true) == 300s);

    policy.initial_delay = 5s;
    policy.max_delay = 7s;
    CHECK(policy.next_delay(0s, false) == 5s);
    CHECK(policy.next_delay(5s, false) == 7s);
}

// build() checks the configuration immediately, not only in connect(). A custom
// transport factory only waives the TLS credentials.
TEST_CASE("builder validates credentials up front; a transport factory only waives TLS")
{
    // Also builds/tears down the client's IO thread (data-race gate under TSan/ASan).
    auto nothing = Client::builder(Endpoint{"127.0.0.1"}).build();
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error().domain == ErrorDomain::Configuration);
    CHECK(nothing.error().code == ErrorCode::MissingCredentials);

    FakeNetwork net;
    auto without_hmac = Client::builder(Endpoint{"fake"}).with_transport_factory(net.factory()).build();
    REQUIRE_FALSE(without_hmac.has_value());
    CHECK(without_hmac.error().code == ErrorCode::MissingCredentials);

    auto with_hmac = Client::builder(Endpoint{"fake"})
                         .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                         .with_transport_factory(net.factory())
                         .build();
    CHECK(with_hmac.has_value());
}

TEST_CASE("client reaches Ready over the fake transport and reports the device")
{
    ClientHarness h;
    h.net.device_options.fw_version = "4.40.2";
    auto info = h.connect_ready();

    CHECK(info->device_id == "esp32-test");
    CHECK(info->firmware_version == "4.40.2");
    CHECK(info->auth_kid == "1");
    CHECK(info->protocol_version == 2);
    CHECK(h.client->connection_info()->device_id == "esp32-test");
    CHECK(h.net.dial_count() == 1);

    const auto sequence = h.state_sequence();
    REQUIRE(sequence.size() >= 3);
    CHECK(sequence[0] == ClientState::Resolving);
    CHECK(sequence[1] == ClientState::FountainHandshaking);
    CHECK(sequence[2] == ClientState::Ready);
    CHECK(h.last_change_to(ClientState::Ready)->info->device_id == "esp32-test");

    // The proof was answered with ota_none, the device is running.
    CHECK(h.net.current_device()->running());

    auto closed = h.client->disconnect();
    CHECK(closed.has_value());
    CHECK(h.client->state() == ClientState::Disconnected);
    CHECK(h.net.current_transport()->close_code()->first == transport::kCloseNormal);
}

TEST_CASE("connect() while Ready answers immediately without a second dial")
{
    ClientHarness h;
    h.connect_ready();
    auto again = h.client->connect();
    REQUIRE(again.has_value());
    CHECK(again->device_id == "esp32-test");
    CHECK(h.net.dial_count() == 1);
}

TEST_CASE("reads, writes, commands and raw requests flow through the real session")
{
    ClientHarness h;
    h.net.device_options.values["System_Uptime"] = 4242;
    h.connect_ready();

    auto uptime = h.client->datapoints().read(dp::System_Uptime);
    REQUIRE(uptime.has_value());
    CHECK(*uptime == 4242u);
    CHECK(h.client->datapoints().cached(dp::System_Uptime)->quality == DataQuality::Good);

    auto written = h.client->datapoints().write(dp::Fon_Min_Pressure, 2.25f);
    REQUIRE(written.has_value());
    CHECK(written->applied());
    CHECK(h.client->datapoints().cached(dp::Fon_Min_Pressure)->value == 2.25f);
    CHECK(h.client->datapoints().cached(dp::Fon_Min_Pressure)->source == DatapointSource::WriteReadback);

    auto off = h.client->commands().set_state(FountainState::Off);
    REQUIRE(off.has_value());
    CHECK(off->applied());

    auto raw = h.client->raw().request({.type = "dp_read", .body = {{"names", {"Fon_Current_State"}}}});
    REQUIRE(raw.has_value());
    CHECK((*raw)["type"] == "dp_report");

    // What arrived at the device? dp_write/command are signed, dp_read is not.
    const auto frames = h.net.current_device()->received();
    bool write_signed = false, command_off = false, read_unsigned = false;
    for (const auto& f : frames) {
        if (f["type"] == "dp_write") write_signed = f.contains("auth") && f["dp"]["Fon_Min_Pressure"] == 2.25;
        if (f["type"] == "command") command_off = f.contains("auth") && f["target_state"] == "Off";
        if (f["type"] == "dp_read") read_unsigned = !f.contains("auth");
    }
    CHECK(write_signed);
    CHECK(command_off);
    CHECK(read_unsigned);

    const auto metrics = h.client->metrics();
    CHECK(metrics.completed >= 4);
    CHECK(metrics.timeouts == 0);
}

TEST_CASE("first connection failure is reported and not retried")
{
    ClientHarness h;
    h.net.script.push_back(make_error(ErrorDomain::Tcp, ErrorCode::ConnectFailed, "refused"));

    auto info = h.client->connect();
    REQUIRE_FALSE(info.has_value());
    CHECK(info.error().code == ErrorCode::ConnectFailed);
    CHECK(h.client->state() == ClientState::Disconnected);
    CHECK(h.last_change_to(ClientState::Disconnected)->cause->code == ErrorCode::ConnectFailed);

    std::this_thread::sleep_for(1300ms);   // > initial_delay
    CHECK(h.net.dial_count() == 1);        // no auto-reconnect before the first Ready
}

TEST_CASE("peer close after Ready triggers exponential reconnect and marks the cache stale")
{
    ClientHarness h;
    h.net.device_options.values["System_Uptime"] = 7;
    h.connect_ready();
    REQUIRE(h.client->datapoints().read(dp::System_Uptime).has_value());

    // Attempt 2 fails, attempt 3 succeeds: intervals 1 s, then 2 s.
    h.net.script.push_back(std::nullopt);   // attempt 1 (already happened) — placeholder
    h.net.script.clear();
    h.net.script.push_back(make_error(ErrorDomain::Tcp, ErrorCode::ConnectFailed, "refused"));

    const auto dropped_at = Clock::now();
    h.net.transport(0)->drop();

    REQUIRE(eventually([&] { return h.client->state() == ClientState::Reconnecting; }));
    CHECK(h.client->datapoints().cached(dp::System_Uptime)->quality == DataQuality::Stale);
    CHECK(h.client->datapoints().cached(dp::System_Uptime)->value == 7u);
    CHECK(h.last_change_to(ClientState::Reconnecting)->cause.has_value());

    REQUIRE(h.net.wait_dials(3, 6s));
    REQUIRE(eventually([&] { return h.client->ready(); }, 5s));

    // Measured intervals: loss -> attempt 2 and attempt 2 -> attempt 3.
    const auto dials = h.net.dial_times();
    const double first_gap = ClientHarness::seconds_between(dropped_at, dials[1]);
    const double second_gap = ClientHarness::seconds_between(dials[1], dials[2]);
    CHECK(first_gap >= 0.9);
    CHECK(first_gap < 1.6);
    CHECK(second_gap >= 1.9);
    CHECK(second_gap < 2.8);

    // After Ready the cache is freshly readable again and the backoff is reset.
    REQUIRE(h.client->datapoints().read(dp::System_Uptime).has_value());
    CHECK(h.client->datapoints().cached(dp::System_Uptime)->quality == DataQuality::Good);
}

TEST_CASE("authentication failure on reconnect uses the fixed authentication delay")
{
    ClientHarness h;
    h.connect_ready();

    // Second connection: the device reports a foreign identity -> 4004.
    FakeDevice::Options impostor = h.net.device_options;
    impostor.device_id = "esp32-other";
    h.net.per_attempt[1] = impostor;

    const auto dropped_at = Clock::now();
    h.net.transport(0)->drop();

    REQUIRE(h.net.wait_transports(2));
    REQUIRE(eventually([&] {
        auto change = h.last_change_to(ClientState::Reconnecting);
        return change && change->cause && change->cause->domain == ErrorDomain::Authentication;
    }, 4s));
    CHECK(h.net.transport(1)->close_code()->first == transport::kCloseAuthFailed);

    REQUIRE(h.net.wait_dials(3, 6s));
    REQUIRE(eventually([&] { return h.client->ready(); }, 5s));

    const auto dials = h.net.dial_times();
    CHECK(ClientHarness::seconds_between(dropped_at, dials[1]) < 1.6);
    const double auth_gap = ClientHarness::seconds_between(dials[1], dials[2]);
    CHECK(auth_gap >= 1.9);   // authentication_delay = 2 s, not backoff 2^n
    CHECK(auth_gap < 2.8);
}

TEST_CASE("disabled reconnect leaves the client disconnected after a loss")
{
    auto options = ClientHarness::quick_options();
    options.reconnect.enabled = false;
    ClientHarness h(options);
    h.connect_ready();

    h.net.transport(0)->drop(make_error(ErrorDomain::WebSocket, ErrorCode::TransportClosed, "reset"));
    REQUIRE(eventually([&] { return h.client->state() == ClientState::Disconnected; }));
    CHECK(h.last_change_to(ClientState::Disconnected)->cause->code == ErrorCode::TransportClosed);
    std::this_thread::sleep_for(1300ms);
    CHECK(h.net.dial_count() == 1);

    // A manual connect() works again afterwards.
    CHECK(h.connect_ready().has_value());
    CHECK(h.net.dial_count() == 2);
}

TEST_CASE("disconnect during backoff cancels the pending reconnect")
{
    ClientHarness h;
    h.connect_ready();
    h.net.transport(0)->drop();
    REQUIRE(eventually([&] { return h.client->state() == ClientState::Reconnecting; }));

    CHECK(h.client->disconnect().has_value());
    CHECK(h.client->state() == ClientState::Disconnected);
    std::this_thread::sleep_for(1300ms);
    CHECK(h.net.dial_count() == 1);
}

// The old timer must not trigger a third dial attempt.
TEST_CASE("manual connect during backoff replaces the timer")
{
    ClientHarness h;
    h.connect_ready();
    h.net.transport(0)->drop();
    REQUIRE(eventually([&] { return h.client->state() == ClientState::Reconnecting; }));

    const auto before = Clock::now();
    auto info = h.client->connect();   // immediately, not only after 1 s
    REQUIRE(info.has_value());
    CHECK(ClientHarness::seconds_between(before, Clock::now()) < 0.8);
    CHECK(h.net.dial_count() == 2);
}

TEST_CASE("silent device runs into the handshake timeout")
{
    auto options = ClientHarness::quick_options();
    options.handshake_timeout = 300ms;
    ClientHarness h(options);
    h.net.device_options.send_hello = false;

    const auto before = Clock::now();
    auto info = h.client->connect();
    REQUIRE_FALSE(info.has_value());
    CHECK(info.error().code == ErrorCode::HandshakeFailed);
    CHECK(ClientHarness::seconds_between(before, Clock::now()) < 1.5);
    CHECK(h.net.transport(0)->close_code()->first == transport::kCloseProtocolError);
    // connect() may return before the IO thread has finished tearing the
    // attempt down, so give the state a moment to settle.
    for (int i = 0; i < 100 && h.client->state() != ClientState::Disconnected; i++) {
        std::this_thread::sleep_for(10ms);
    }
    CHECK(h.client->state() == ClientState::Disconnected);
}

TEST_CASE("unanswered requests time out with RequestTimeout")
{
    auto options = ClientHarness::quick_options();
    options.default_request_timeout = 300ms;
    ClientHarness h(options);
    h.connect_ready();
    h.net.current_device()->options().answer_requests = false;

    auto read = h.client->datapoints().read(dp::System_Uptime);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().code == ErrorCode::RequestTimeout);
    CHECK(h.client->metrics().timeouts == 1);
    CHECK(h.client->ready());   // a timeout does not kill the session
}

TEST_CASE("unsolicited reports and events reach cache, subscriptions and the event bus")
{
    ClientHarness h;
    h.connect_ready();

    std::promise<float> pressure_seen;
    auto sub = h.client->datapoints().subscribe(dp::Fon_Current_Pressure, [&](const DatapointChange<float>& c) {
        pressure_seen.set_value(c.value);
    });
    std::promise<DeviceAlert> alert_seen;
    auto alert_token = h.client->events().on_device_alert([&](const DeviceAlert& a) { alert_seen.set_value(a); });
    std::promise<OtaStatus> ota_seen;
    auto ota_token = h.client->events().on_ota_status([&](const OtaStatus& s) { ota_seen.set_value(s); });
    std::promise<std::string> unknown_seen;
    auto unknown_token = h.client->events().on_unknown_message(
        [&](std::string_view type, const json&) { unknown_seen.set_value(std::string(type)); });

    // The last message as a raw frame with a type the client does not know.
    auto device = h.net.current_device();
    device->push("dp_report", {{"seq", 5}, {"dp", {{"Fon_Current_Pressure", 2.75}}}});
    device->push("device_alert", {{"code", "overpressure"}, {"severity", "warn"},
                                  {"datapoint", "Fon_Current_Pressure"}, {"value", 4.6}, {"threshold", 4.5}});
    device->push("ota_status", {{"target_version", "9.9.10"}, {"state", "downloading"}, {"progress_pct", 42}});
    h.net.current_transport()->deliver_raw(R"({"v":2,"type":"brand_new_type","x":1})");

    auto pressure = pressure_seen.get_future();
    REQUIRE(pressure.wait_for(3s) == std::future_status::ready);
    CHECK(pressure.get() == 2.75f);
    CHECK(h.client->datapoints().cached(dp::Fon_Current_Pressure)->source == DatapointSource::UnsolicitedReport);
    CHECK(h.client->datapoints().cached(dp::Fon_Current_Pressure)->report_sequence == 5u);

    auto alert = alert_seen.get_future();
    REQUIRE(alert.wait_for(3s) == std::future_status::ready);
    const DeviceAlert a = alert.get();
    CHECK(a.code == "overpressure");
    CHECK(a.value.value() == 4.6f);
    CHECK(a.threshold.value() == 4.5f);

    auto ota = ota_seen.get_future();
    REQUIRE(ota.wait_for(3s) == std::future_status::ready);
    CHECK(ota.get().progress_pct == 42);

    auto unknown = unknown_seen.get_future();
    REQUIRE(unknown.wait_for(3s) == std::future_status::ready);
    CHECK(unknown.get() == "brand_new_type");
    CHECK(h.client->ready());
}

TEST_CASE("poller runs on the client tick and re-reads once-points after a reconnect")
{
    ClientHarness h;
    h.connect_ready();

    h.client->polling().set_keepalive(0s);
    h.client->polling().once(dp::Device_Serial_Number);
    h.client->polling().every(200ms, dp::Fon_Current_Pressure);
    h.client->polling().start();

    // Counts how often the datapoint occurred in this device's dp_read frames.
    auto count_reads = [&](std::shared_ptr<FakeDevice> device, const char* name) {
        std::size_t n = 0;
        for (const auto& f : device->received()) {
            if (f["type"] != "dp_read") continue;
            for (const auto& entry : f["names"]) if (entry == name) n++;
        }
        return n;
    };

    auto first = h.net.current_device();
    REQUIRE(eventually([&] { return count_reads(first, "Fon_Current_Pressure") >= 3; }, 3s));
    CHECK(count_reads(first, "Device_Serial_Number") == 1);
    CHECK(h.client->polling().stats().requests >= 3);

    // Connection loss; after the reconnect only the second device counts.
    h.net.transport(0)->drop();
    REQUIRE(h.net.wait_transports(2, 5s));
    REQUIRE(eventually([&] { return h.client->ready(); }, 5s));
    auto second = h.net.current_device();
    REQUIRE(eventually([&] { return count_reads(second, "Device_Serial_Number") == 1; }, 3s));
    CHECK(eventually([&] { return count_reads(second, "Fon_Current_Pressure") >= 2; }, 3s));

    h.client->polling().stop();
}

TEST_CASE("rejected writes come back as results, not errors, through the client")
{
    ClientHarness h;
    h.net.device_options.reject_writes = true;
    h.connect_ready();

    auto written = h.client->datapoints().write(dp::Fon_Min_Pressure, 2.5f);
    REQUIRE(written.has_value());
    CHECK_FALSE(written->applied());
    REQUIRE(written->errors.size() == 1);
    CHECK(written->errors[0].datapoint == "Fon_Min_Pressure");
    CHECK(written->errors[0].reason == "out_of_range");
}

TEST_CASE("client destructor shuts down a connected client cleanly")
{
    FakeNetwork net;
    std::shared_ptr<FakeTransport> transport;
    {
        auto built = Client::builder(Endpoint{"fake"})
                         .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                         .with_transport_factory(net.factory())
                         .build();
        REQUIRE(built.has_value());
        Client client = std::move(*built);
        REQUIRE(client.connect().has_value());
        transport = net.current_transport();
    }   // ~Client: close + IO thread join, no hang
    REQUIRE(transport);
    CHECK_FALSE(transport->is_open());
    CHECK(transport->close_code()->first == transport::kCloseNormal);
}

// Regression: after an explicit disconnect() a new session begins; a failed
// connect() is a first-connection error again. Previously the flag "was
// Ready once before" stayed set and the client went into Reconnecting.
TEST_CASE("a failed connect after disconnect() is reported and not retried")
{
    ClientHarness h;
    h.connect_ready();
    REQUIRE(h.client->disconnect().has_value());

    h.net.script.push_back(make_error(ErrorDomain::Tcp, ErrorCode::ConnectFailed, "refused"));
    auto again = h.client->connect();
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().code == ErrorCode::ConnectFailed);
    CHECK(h.client->state() == ClientState::Disconnected);

    // Even after the shortest backoff (1 s) no new attempt follows.
    std::this_thread::sleep_for(1500ms);
    CHECK(h.client->state() == ClientState::Disconnected);
    CHECK(h.net.dial_count() == 2);
}
