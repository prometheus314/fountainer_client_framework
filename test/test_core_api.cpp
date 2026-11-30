// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Small core API that otherwise only runs indirectly: Result/Status, errors,
// Endpoint, Logger and detail::sync_wait.
#include <catch2/catch_test_macros.hpp>

// Designated initializers with default members are intentional here.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <set>
#include <thread>

#include <fountainer/detail/sync_wait.hpp>
#include <fountainer/endpoint.hpp>
#include <fountainer/error.hpp>
#include <fountainer/logging/logger.hpp>
#include <fountainer/result.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

TEST_CASE("Result<T> and Status: value access, value_or, error conversion between types")
{
    Result<int> good = 7;
    REQUIRE(good.has_value());
    CHECK(static_cast<bool>(good));
    CHECK(good.value() == 7);
    CHECK(*good == 7);
    CHECK(good.value_or(1) == 7);

    Result<std::string> text = std::string("abc");
    CHECK(text->size() == 3);
    std::string moved = std::move(text).value();
    CHECK(moved == "abc");

    Result<int> bad = fail(validation_error(ErrorCode::OutOfRange, "too big"));
    REQUIRE_FALSE(bad.has_value());
    CHECK_FALSE(static_cast<bool>(bad));
    CHECK(bad.value_or(42) == 42);
    CHECK(bad.error().code == ErrorCode::OutOfRange);
    CHECK(bad.error().message == "too big");

    // Errors move losslessly into other Result types and to Result<void>.
    Result<double> converted(bad);
    REQUIRE_FALSE(converted.has_value());
    CHECK(converted.error().code == ErrorCode::OutOfRange);
    Status as_status(bad);
    REQUIRE_FALSE(as_status.has_value());
    CHECK(as_status.error().message == "too big");

    Error taken = std::move(bad).error();
    CHECK(taken.domain == ErrorDomain::Validation);

    Status success = ok();
    CHECK(success.has_value());
    success.value();   // no-op, must not throw
    Status failure = fail(internal_error("boom"));
    CHECK_FALSE(failure.has_value());
    CHECK(failure.error().domain == ErrorDomain::Internal);
    CHECK(std::move(failure).error().message == "boom");
}

TEST_CASE("error factories set domain, code, context and the retry hint")
{
    const Error protocol = protocol_error(ErrorCode::MalformedMessage, "bad json");
    CHECK(protocol.domain == ErrorDomain::Protocol);
    CHECK(protocol.code == ErrorCode::MalformedMessage);
    CHECK_FALSE(protocol.retryable);

    const Error internal = internal_error("x");
    CHECK(internal.domain == ErrorDomain::Internal);
    CHECK(internal.code == ErrorCode::Internal);

    CHECK(timeout_error("dp_read").operation == "dp_read");
    CHECK(timeout_error("dp_read").code == ErrorCode::RequestTimeout);
    CHECK(timeout_error("dp_read").retryable);
    CHECK(disconnected_error("op").domain == ErrorDomain::Disconnected);
    CHECK(cancelled_error("op").code == ErrorCode::Cancelled);
    CHECK(validation_error(ErrorCode::OutOfRange, "m", "Dp").datapoint == "Dp");
    CHECK_FALSE(config_error(ErrorCode::MissingCredentials, "x").retryable);

    // Retry default only for transient domains.
    CHECK(make_error(ErrorDomain::Dns, ErrorCode::ResolveFailed, "").retryable);
    CHECK(make_error(ErrorDomain::Tcp, ErrorCode::ConnectFailed, "").retryable);
    CHECK(make_error(ErrorDomain::RateLimit, ErrorCode::RateLimited, "").retryable);
    CHECK_FALSE(make_error(ErrorDomain::Authentication, ErrorCode::AuthRejected, "").retryable);
    CHECK_FALSE(make_error(ErrorDomain::Tls, ErrorCode::CertificateRejected, "").retryable);
    CHECK_FALSE(validation_error(ErrorCode::OutOfRange, "m").datapoint.has_value());

    Error full = make_error(ErrorDomain::Remote, ErrorCode::RemoteRejected, "no");
    full.operation = "dp_write";
    full.datapoint = "Fon_Min_Pressure";
    full.remote_detail = "out_of_range";
    CHECK(full.to_string() ==
          "remote/remote_rejected: no [op=dp_write] [dp=Fon_Min_Pressure] [remote=out_of_range]");
    CHECK(Error{}.to_string() == "internal/internal");
}

TEST_CASE("every ErrorCode and ErrorDomain has its own name")
{
    std::set<std::string_view> codes;
    for (int i = 0; i <= static_cast<int>(ErrorCode::Internal); i++) {
        const auto name = to_string(static_cast<ErrorCode>(i));
        CHECK_FALSE(name.empty());
        codes.insert(name);
    }
    CHECK(codes.size() == static_cast<std::size_t>(ErrorCode::Internal) + 1);

    std::set<std::string_view> domains;
    for (int i = 0; i <= static_cast<int>(ErrorDomain::Internal); i++) {
        domains.insert(to_string(static_cast<ErrorDomain>(i)));
    }
    CHECK(domains.size() == static_cast<std::size_t>(ErrorDomain::Internal) + 1);
}

TEST_CASE("Endpoint defaults and to_string")
{
    Endpoint endpoint{"192.0.2.10"};
    CHECK(endpoint.port == kDefaultLocalPort);
    CHECK(endpoint.path == "/ws");
    CHECK(endpoint.subprotocol == "fountain");
    CHECK(endpoint.to_string() == "wss://192.0.2.10:4443/ws");
    CHECK(Endpoint{"device.example", 8443, "/x"}.to_string() == "wss://device.example:8443/x");
}

TEST_CASE("logger: sink, level filter by enum and by name, convenience functions")
{
    std::vector<std::pair<log::Level, std::string>> seen;
    log::set_sink([&](log::Level level, const char* category, const std::string& message) {
        seen.emplace_back(level, std::string(category) + ":" + message);
    });

    log::set_level(log::Level::Trace);
    log::trace("T", "a");
    log::debug("T", "b");
    log::info("T", "c");
    log::warn("T", "d");
    log::error("T", "e");
    CHECK(seen.size() == 5);
    CHECK(seen.front().second == "T:a");
    CHECK(seen.back().first == log::Level::Error);

    // Level by name: only Warn and higher reach the sink.
    seen.clear();
    log::set_level("warn");
    log::info("T", "hidden");
    log::write(log::Level::Warn, "T", "shown");
    log::error("T", "shown too");
    CHECK(seen.size() == 2);

    seen.clear();
    log::set_level("bogus");   // unknown name changes nothing
    log::info("T", "still hidden");
    CHECK(seen.empty());
    log::set_level("error");
    log::warn("T", "hidden");
    CHECK(seen.empty());
    log::set_level("trace");
    log::trace("T", "visible");
    CHECK(seen.size() == 1);

    // Remove the sink (stderr default): it must not receive anything any more.
    log::set_sink(nullptr);
    log::set_level(log::Level::Info);
    log::info("T", "back to stderr");
    CHECK(seen.size() == 1);
}

// A rejecting runner stands for a call from the IO thread: error instead of blocking.
TEST_CASE("detail::sync_wait: unbound runner, refused runner and delivered result")
{
    detail::BlockingRunner unbound;
    auto none = detail::sync_wait<int>(unbound, [](auto done) { done(1); });
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().code == ErrorCode::Internal);

    detail::BlockingRunner refuse = [](std::function<void()>) -> Status {
        return fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState, "io thread"));
    };
    auto refused = detail::sync_wait<int>(refuse, [](auto done) { done(1); });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == ErrorCode::InvalidState);

    // Work on another thread, the result arrives later.
    std::thread worker;
    detail::BlockingRunner threaded = [&](std::function<void()> work) -> Status {
        worker = std::thread(std::move(work));
        return ok();
    };
    auto value = detail::sync_wait<int>(threaded, [](auto done) {
        std::this_thread::sleep_for(20ms);
        done(41 + 1);
    });
    worker.join();
    REQUIRE(value.has_value());
    CHECK(*value == 42);
}
