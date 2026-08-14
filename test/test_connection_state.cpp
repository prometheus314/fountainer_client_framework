#include <fountainer/network/backoff.hpp>
#include <fountainer/network/connection_error.hpp>
#include <fountainer/network/connection_state.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace fountainer::network;
using std::chrono::seconds;

TEST_CASE("connection states have names")
{
    CHECK(to_string(ConnectionState::Disconnected) == "DISCONNECTED");
    CHECK(to_string(ConnectionState::Resolving) == "RESOLVING");
    CHECK(to_string(ConnectionState::Connecting) == "CONNECTING");
    CHECK(to_string(ConnectionState::TlsHandshake) == "TLS_HANDSHAKE");
    CHECK(to_string(ConnectionState::WebSocketHandshake) == "WS_HANDSHAKE");
    CHECK(to_string(ConnectionState::Connected) == "CONNECTED");
    CHECK(to_string(ConnectionState::Closing) == "CLOSING");
    CHECK(to_string(ConnectionState::ReconnectWait) == "RECONNECT_WAIT");
}

TEST_CASE("error classes have names")
{
    CHECK(to_string(ConnectionErrorClass::Temporary) == "temporary");
    CHECK(to_string(ConnectionErrorClass::Authentication) == "authentication");
    CHECK(to_string(ConnectionErrorClass::Configuration) == "configuration");
    CHECK(to_string(ConnectionErrorClass::Protocol) == "protocol");
    CHECK(to_string(ConnectionErrorClass::Fatal) == "fatal");
}

TEST_CASE("backoff doubles until capped")
{
    ReconnectBackoff backoff(seconds(1), seconds(30));

    CHECK(backoff.next() == seconds(1));
    CHECK(backoff.next() == seconds(2));
    CHECK(backoff.next() == seconds(4));
    CHECK(backoff.next() == seconds(8));
    CHECK(backoff.next() == seconds(16));
    CHECK(backoff.next() == seconds(30));
    CHECK(backoff.next() == seconds(30));
}

TEST_CASE("backoff reset starts over")
{
    ReconnectBackoff backoff(seconds(2), seconds(10));

    CHECK(backoff.next() == seconds(2));
    CHECK(backoff.next() == seconds(4));

    backoff.reset();

    CHECK(backoff.next() == seconds(2));
}

TEST_CASE("backoff honors max below initial doubling")
{
    ReconnectBackoff backoff(seconds(5), seconds(5));

    CHECK(backoff.next() == seconds(5));
    CHECK(backoff.next() == seconds(5));
}
