# API Concept — C++ Client for Fountain / ESP32-S3

**As of:** 2026-08-16  
**Basis:** C++ client before the conversion into a library, and the ESP32-S3 firmware  
**Goal:** A long-lived, ergonomic C++ API for local maintenance/client applications that allows the same Fountain protocol core to be reused later in server/backend applications.

---

## 1. Executive Summary

The existing C++ code is a usable technical foundation for TLS/WSS, the Fountain handshake, HMAC authentication, reconnect and simple request/response sequences. As a **framework API**, however, it is still too strongly oriented towards the transport and towards a test program:

- the public application works indirectly through a configuration file and `sequence`;
- datapoints are largely string/JSON-driven at runtime;
- responses are frequently logged instead of being delivered to the application as typed domain objects;
- a `pending_` mechanism exists, but the layer above it uses a single shared request timer and is effectively sequential;
- timeout/disconnect are signalled via `null` JSON;
- unsolicited `dp_report`, `device_alert`, `heartbeat` and `ota_status` messages are not transferred into managed state;
- there is no datapoint catalog on the client side, no cache, no polling scheduler and no stable high-level API;
- the current HMAC configuration is tailored to exactly one device/KID/key and is therefore insufficient for a backend.

The goal should be a **multi-layered API**:

```text
Application / Qt / CLI / Backend
            |
            v
+-----------------------------+
| fountainer::Client          |
|  datapoints()               |
|  polling()                  |
|  commands()                 |
|  logs()                     |
|  maintenance()/ota()        |
|  events()                   |
+-----------------------------+
            |
            v
+-----------------------------+
| DatapointManager            |
| DatapointPoller             |
| RequestDispatcher           |
+-----------------------------+
            |
            v
+-----------------------------+
| Fountain Controller Session |
| handshake / HMAC / replay   |
| correlation / message codec |
+-----------------------------+
            |
            v
+-----------------------------+
| ITextTransport              |
+-----------------------------+
       |               |
       v               v
 WSS Dialer       Accepted WSS
 PC -> ESP        ESP -> Backend
```

The key design decision is:

> **Transport, Fountain protocol, datapoint model and application API must not be the same class.**

The normal developer experience should look like this:

```cpp
using namespace std::chrono_literals;
using namespace fountainer;

Client client{Endpoint{"192.168.1.120", 4443, "/ws"}};

client.security().set_tls(
    TlsCredentials::mutual_tls(
        "ca.crt.pem",
        "client.crt.pem",
        "client.key.pem"
    )
);

client.security().set_hmac(
    HmacCredentials::from_file("1", "device.hmac")
);

auto connection = client.connect();
if (!connection) {
    std::cerr << connection.error().message << '\n';
    return 1;
}

auto pressure = client.datapoints().read(dp::Fon_Current_Pressure);
if (!pressure) {
    std::cerr << pressure.error().message << '\n';
    return 1;
}

auto write = client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
if (!write || !write->applied()) {
    // handle transport/protocol error or remote rejection
}
```

For continuous values:

```cpp
auto& poll = client.polling();

poll.every(
    1s,
    dp::Fon_Current_Pressure,
    dp::Fon_Current_State,
    dp::Fon_Relay_Output
);

poll.every(
    5s,
    dp::System_RSSI,
    dp::System_Uptime
);

poll.start();
```

The application then reads from the managed cache:

```cpp
auto cached = client.datapoints().cached(dp::Fon_Current_Pressure);
```

or registers a typed callback:

```cpp
auto subscription = client.datapoints().subscribe(
    dp::Fon_Current_Pressure,
    [](const DatapointChange<float>& change) {
        update_pressure_view(change.value);
    }
);
```

---

## 2. Sources

### 2.1 C++ client (state before the conversion)

The implementation files under `src/` were examined, in particular:

- `application.cpp`
- `config.cpp`
- `network/connection_manager.cpp`
- `network/wss_client.cpp`
- `protocol/fountain_protocol_handler.cpp`
- `protocol/fountain_session.cpp`
- `protocol/auth.cpp`
- `protocol/envelope.cpp`
- `security/tls_context.cpp`

The assessment of the API as it was at the time is based on this implementation.

### 2.2 Firmware

The firmware contains the protocol and datapoint definitions completely enough for a reliable interface analysis:

- `components/datapoints/dp_list.def`
- `components/datapoints/datapoints.{h,c}`
- `components/clientside_protocol/include/fountain_msgs.h`
- `components/clientside_protocol/src/fp_session.c`
- `network/local_server/local_protocol.c`
- `network/local_server/local_server.{h,c}`
- `network/local_server/local_rate_limit.h`
- `network/task_com.c`
- `device/command.c`

`dp_list.def` is explicitly designed as the **single source of truth** for datapoints.

Current catalog:

- **104 datapoints in total**
- **59 RO**
- **45 RW**
- **53 VOLATILE**
- **47 NVS**
- **4 STATIC**

---

## 3. Actual communication contract of the firmware

### 3.1 Roles

An important peculiarity:

- At the network level, the PC application is the **WebSocket client** for local access.
- At the Fountain protocol level, the ESP32 remains the **device** and starts the handshake with `hello`.
- Within the Fountain protocol, the PC application plays the **controller/server role**.

This matters for class names. An internal class `FountainClientSession` would be misleading. Recommended:

```text
ControllerSession
FountainControllerSession
```

or, neutrally:

```text
FountainSession
```

with a clearly documented role direction.

The high-level class may still be called `Client`, because from the point of view of the desktop/backend application it consumes a device.

### 3.2 Local transport

The local server is:

```text
wss://<device-ip>:4443/ws
WebSocket subprotocol: fountain
mTLS: required
```

Relevant firmware limits:

| Property | Firmware value |
|---|---:|
| Max. incoming local text frame | 4096 bytes |
| RX queue | 8 |
| RX frame pool | 4 × 4096 bytes |
| Rate-limit burst | 20 frames |
| Rate-limit refill | 5 frames/s |
| Rate-limit strikes | 3 in 10 s -> disconnect |
| Idle timeout | 300 s without a received frame |
| Heartbeat, local | disabled (`0`) |
| Periodic `dp_report`, local | disabled (`0`) |

This results in the following API requirements:

1. Polling reads must be batched.
2. Polling must not starve control messages.
3. A single polling cycle must not generate one request per datapoint.
4. The client must generate a **Fountain-level keepalive**.
5. A WebSocket ping/pong alone is not sufficient locally: `last_activity_us` is updated when a WebSocket text frame is received.
6. The client should allow at least 64 KiB for incoming responses; on the firmware side, log batches can reach a payload budget of roughly 24 KiB.

### 3.3 Handshake

The expected sequence is:

```text
ESP/Device                         C++ Controller
    |                                  |
    |----------- hello --------------->|
    |<---------- hello_ack ------------|
    |----------- ota_check ------------>|  signed session proof
    |<---------- ota_none --------------|  local default
    |                                  |
    |             RUNNING              |
```

`connect()` on the high-level API counts as **successful only** once the Fountain session has reached `RUNNING`. A successful TCP/TLS/WebSocket handshake alone must not count as `Client::connected()`.

`ConnectionInfo` should contain at least:

```cpp
struct ConnectionInfo {
    std::string device_id;
    std::string serial;
    std::string firmware_version;
    std::string hardware_revision;
    std::string boot_reason;

    std::uint8_t protocol_version;
    std::string auth_scheme;
    std::string auth_scope;
    std::string auth_kid;
};
```

### 3.4 Protocol messages

| Message | Direction | Purpose | High-level mapping |
|---|---|---|---|
| `hello` | Device -> Controller | identity/negotiation | `connect()` internally |
| `hello_ack` | Controller -> Device | negotiation/auth | `connect()` internally |
| `protocol_mismatch` | Device -> Controller | no common protocol | `ConnectError::ProtocolMismatch` |
| `ota_check` | Device -> Controller | session proof + OTA query | `connect()` / `OtaPolicy` |
| `ota_none` | Controller -> Device | no update | local default |
| `ota_available` | Controller -> Device | offer an update | Backend/OTA |
| `ota_cancel` | Controller -> Device | cancel OTA | Maintenance/OTA |
| `ota_status` | Device -> Controller | OTA progress | Event |
| `heartbeat` | Device -> Controller | liveness | Event/State |
| `dp_read` | Controller -> Device | read values | `DatapointManager::read()` |
| `dp_report` | Device -> Controller | read reply / push | Cache + Event |
| `dp_write` | Controller -> Device | atomic write | `DatapointManager::write()` |
| `dp_write_result` | Device -> Controller | write result + readback | `WriteResult` |
| `command` | Controller -> Device | action | `CommandService` |
| `command_result` | Device -> Controller | result | `CommandResult` |
| `device_alert` | Device -> Controller | unsolicited alert | Event |
| `error_report` | Device -> Controller | error status | Event/Raw, currently incompletely wired |
| `log_read` | Controller -> Device | current logs | `LogService` |
| `log_read_prev` | Controller -> Device | previous boot | `LogService` |
| `log_batch` | Device -> Controller | log response | `LogBatch` |
| `log_ack_prev` | Controller -> Device | acknowledge previous logs | `LogService` |
| `log_ack_result` | Device -> Controller | ack result | `LogAckResult` |

### 3.5 Current inconsistencies in the protocol model

These points should not be papered over permanently in the C++ client, but corrected in the schema:

1. `dp_write_result` is described in the generated `fountain_msgs.h` with only `status`, `errors`, `readback`. `task_com_apply_dp_write()` can additionally send `warning="nvs_save_failed"` and `network_save`.
2. The message meta table knows log messages, but the generated header file contains no typed `fp_log_*` structures.
3. `ota_check` can semantically be answered with `ota_none` **or** `ota_available`; a single `response` field in the message metadata represents this alternative only inadequately.
4. `error_report` is described as the response to `get_error_report`, but a corresponding command/producer is not consistently present in the examined state.
5. `ota_cancel` is authenticated in the device session code, but the actual cancellation carries the comment "not implemented".
6. For local sessions `on_ota == NULL`; an `ota_available` sent locally therefore does not start an OTA job.

---

## 4. Assessment of the current C++ client

### 4.1 Good parts that should be kept

#### TLS/WSS layering

`TlsContext`, `WssClient` and `ConnectionManager` are, in principle, sensibly separated.

Positive:

- TLS >= 1.2;
- CA verification;
- mTLS client certificate + private key;
- check that key and certificate match;
- DNS/TCP/TLS/WS are treated as separate phases;
- WebSocket text/binary distinction;
- serialised TX queue;
- reconnect with backoff;
- slow retry on authentication errors.

This machinery should be kept, but hidden behind a transport interface.

#### Fountain session

`FountainSession` already contains important foundations:

- fresh nonces per connection;
- HMAC;
- anti-replay;
- sequence numbers;
- `msg_id`;
- `pending_` correlation;
- state machine;
- handling of unknown message types.

This is a good candidate for the future `core` layer.

### 4.2 Main problems from a framework perspective

#### Problem A: `Application` instead of a library API

The entry point is currently essentially:

```text
config file
-> Application
-> ConnectionManager
-> ProtocolHandler
-> sequence
```

That is appropriate for a test program, not for a library.

A Qt app or a backend should not have to produce JSON configuration and test sequences first.

#### Problem B: string/JSON-driven operations

Today:

```cpp
session.request(
    "dp_write",
    {{"dp", {{"Fon_Event_Label", 7}}}},
    callback
);
```

Goal:

```cpp
client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
```

#### Problem C: timeout is not a typed error

`expire_request()` invokes the callback with empty/null JSON. The same pattern is used on disconnect.

A framework must be able to distinguish:

```text
Timeout
Disconnected
TransportError
AuthenticationError
ProtocolError
RemoteRejected
ValidationError
Cancelled
```

#### Problem D: the expected response type is not sufficiently enforced

Correlation is based primarily on `in_reply_to`. A framework should additionally know a set of permitted response types for each pending request:

```text
dp_read       -> {dp_report}
dp_write      -> {dp_write_result}
command       -> {command_result}
log_read      -> {log_batch}
log_read_prev -> {log_batch}
log_ack_prev  -> {log_ack_result}
ota_check     -> {ota_none, ota_available}
```

#### Problem E: global request timer in `FountainProtocolHandler`

`FountainSession` does hold several `pending_` requests, but the handler has a single shared `request_timer_`.

This prevents robust parallelisation.

Each pending request needs:

```cpp
struct PendingRequest {
    MessageType request_type;
    SmallSet<MessageType> allowed_responses;
    Deadline deadline;
    CompletionHandler completion;
    CancellationState cancellation;
};
```

#### Problem F: unsolicited events are only logged

`heartbeat`, `dp_report`, `device_alert`, `error_report` and `ota_status` must become domain events.

Logging is observability, not an API.

#### Problem G: WSS-connected is conflated with protocol-ready

`ConnectionManager::handle_connected()` is called after the WebSocket handshake. At that point the Fountain session is not yet authenticated.

The high-level API needs separate states:

```cpp
enum class ClientState {
    Disconnected,
    Resolving,
    TcpConnecting,
    TlsHandshaking,
    WebSocketHandshaking,
    FountainHandshaking,
    Ready,
    Reconnecting,
    Closing
};
```

#### Problem H: fixed HMAC identity

Currently:

```text
device_id
kid
hmac_key
```

in a fixed session configuration.

A backend needs:

```cpp
class CredentialProvider {
public:
    virtual Result<HmacKey> resolve(
        std::string_view device_id,
        std::string_view kid
    ) = 0;
};
```

Local app:

```text
FixedCredentialProvider
```

Backend:

```text
DatabaseCredentialProvider
VaultCredentialProvider
```

---

## 5. Comparison with established APIs

The target API should not copy any foreign API, but it should adopt proven patterns.

### 5.1 open62541 / OPC UA

open62541 is the strongest conceptual comparison for this project.

Relevant patterns:

- explicit client object;
- client configuration separated from the actual connect;
- SecureChannel + Session as separate protocol phases;
- direct read/write functions;
- asynchronous service calls;
- subscriptions/monitored items;
- periodic `run_iterate()` or housekeeping;
- exchangeable platform/network plugins.

What should be adopted:

1. **Session success is more than socket success.**
2. Direct `read()`/`write()` methods for frequent operations.
3. Batch service for several values.
4. Subscription mechanism for changes.
5. Transport/platform details kept out of the domain API.
6. Clear status codes and no "null means error".

What need not be adopted:

- the full OPC UA complexity with NodeIds, attributes, browse, services etc.;
- `Variant` as the default for every application. Fountain has a small, statically known datapoint catalog and can be typed more strongly.

### 5.2 libmodbus

libmodbus shows the strength of a small, predictable device API:

```text
create context
-> connect
-> read
-> write
-> close
```

In addition, the same API abstracts different transport backends.

Transferable principles:

- Separate the transport context from the read/write model.
- Few core operations.
- Batch reads/writes as a first-class operation.
- Timeouts/recovery configurable.
- Low-level raw access remains available.

Improvement over libmodbus for Fountain:

- Fountain datapoints have names, types, constraints and access metadata. This information should be usable at compile time in C++.
- Fountain has push events and authentication; a cache/event model therefore makes sense.

### 5.3 Eclipse Paho MQTT C++

Paho C++ provides useful patterns for an asynchronous communication library:

- `async_client`;
- separate `connect_options`;
- separate `ssl_options`;
- tokens for tracking asynchronous operations;
- callback interface;
- automatic reconnect options;
- publish/subscribe as clear domain operations.

Transferable principles:

- Security/connect options are configuration objects of their own.
- Asynchronous core, but simple means of synchronisation.
- Reconnect belongs in the library.
- The event/callback API is an equally important part of the library.

Not to be adopted:

- Fountain is not a broker/topic system. Datapoints should not be artificially modelled as MQTT topics.

### 5.4 Azure IoT C SDK

The Azure IoT C SDK explicitly shows two levels:

- low-level API with `DoWork()`/process loop;
- convenience layer that takes over more of the lifecycle work.

This is particularly relevant for Fountain.

Recommendation:

```text
fountainer-core:
  deterministic, executor-/process-loop-capable

fountainer-client:
  convenience layer, own IO thread optional

fountainer-qt:
  QObject/signal adapter

fountainer-server:
  backend acceptor and device registry
```

This lets embedded/server applications keep control of the event loop, while desktop applications get a simple API.

### 5.5 AWS IoT Device SDK

The AWS IoT Device SDKs also show an established pattern:

- TLS/X.509 as an explicit part of the connection identity;
- device/connection object;
- asynchronous publish/subscribe;
- connection lifecycle events;
- reconnect/queue behaviour in the SDK instead of in every application.

What is particularly relevant for Fountain is that security material is treated as **connection configuration** and does not appear in every request function.

### 5.6 Comparison matrix

| Property | libmodbus | open62541 | Paho C++ | Azure IoT | Recommended for Fountain |
|---|---|---|---|---|---|
| Client object | yes | yes | yes | handle | yes |
| Security config separate | limited | yes | yes | yes | yes |
| Sync read/write | yes | yes | indirect | partly | yes |
| Async API | limited | yes | yes | yes | yes |
| Batch read/write | yes | yes | topics separately | feature-specific | yes, central |
| Typed data model metadata | register-based | Node/Variant | free payload | free payload | **strongly typed datapoints** |
| Subscription/push | no | yes | yes | callbacks | yes |
| Cache in the SDK | no | limited | no | feature-dependent | **yes, DatapointManager** |
| Polling scheduler | application | subscription preferred | broker push | process loop | **yes, Fountain-specific** |
| Exchangeable transport | yes | plugins | network stack | transport provider | **yes, ITextTransport** |
| Backend reuse | server API separate | client/server | broker-oriented | hub-oriented | **shared core, client/server adapters** |

---

## 6. Design goals of the new API

### 6.1 Primary goals

1. **Ergonomic:** a normal user needs no JSON envelopes.
2. **Type-safe:** wrong data types should be caught at compile time wherever possible.
3. **True to the protocol:** HMAC, replay, correlation and wire details remain invisible.
4. **Backend-capable:** session logic must not be tied to an outgoing WSS dialer.
5. **Testable:** transport and clock must be injectable.
6. **Asynchronous internally:** multiple requests and push events must be possible.
7. **Conveniently synchronous:** CLI/test programs should get simple blocking methods.
8. **Rate-limit-aware:** polling and log pull must not overrun the ESP.
9. **Observable:** state changes and errors must be reportable in structured form.
10. **Schema-driven:** datapoints and messages are generated.

### 6.2 Non-goals

- no generic IoT platform;
- no MQTT abstraction;
- no ORM-like "magic" network access through property getters;
- no Qt dependency in the core;
- no hiding of dangerous maintenance commands behind harmless-sounding methods.

---

## 7. Package and module structure

Recommendation:

```text
fountainer/
├── include/fountainer/
│   ├── client.hpp
│   ├── endpoint.hpp
│   ├── security.hpp
│   ├── result.hpp
│   ├── error.hpp
│   ├── connection.hpp
│   │
│   ├── datapoints/
│   │   ├── datapoint.hpp
│   │   ├── catalog.hpp
│   │   ├── generated.hpp
│   │   ├── manager.hpp
│   │   ├── selection.hpp
│   │   ├── write_set.hpp
│   │   └── poller.hpp
│   │
│   ├── commands.hpp
│   ├── logs.hpp
│   ├── maintenance.hpp
│   ├── events.hpp
│   │
│   ├── protocol/
│   │   ├── session.hpp
│   │   ├── messages.generated.hpp
│   │   ├── request_dispatcher.hpp
│   │   ├── envelope.hpp
│   │   ├── auth.hpp
│   │   └── credential_provider.hpp
│   │
│   └── transport/
│       └── text_transport.hpp
│
├── src/
│   ├── client.cpp
│   ├── datapoints/
│   ├── protocol/
│   └── transport/
│       └── beast_wss_transport.cpp
│
├── adapters/
│   ├── qt/
│   └── backend/
│
├── tools/
│   ├── generate_datapoints.py
│   └── generate_messages.py
│
├── examples/
│   ├── simple_client.cpp
│   ├── polling_client.cpp
│   └── configuration_editor.cpp
│
└── tests/
    ├── unit/
    ├── protocol/
    ├── fake_device/
    └── hardware/
```

For long-term backend use, a physical separation into libraries makes sense:

```text
libfountainer-core
libfountainer-client
libfountainer-server
libfountainer-qt        optional
```

---

## 8. `Client` as the high-level facade

### 8.1 Lifecycle

Target flow:

```text
create Client
-> configure endpoint
-> configure TLS/mTLS
-> configure HMAC
-> connect()
-> check ConnectionInfo
-> Read/Write/Polling/Commands/Logs
-> disconnect()
```

API:

```cpp
class Client {
public:
    explicit Client(Endpoint endpoint);

    SecurityConfiguration& security();
    ClientOptions& options();

    Result<ConnectionInfo> connect();
    void async_connect(ConnectCompletion completion);

    Result<void> disconnect();
    void async_disconnect(VoidCompletion completion);

    [[nodiscard]] ClientState state() const noexcept;
    [[nodiscard]] bool ready() const noexcept;

    DatapointManager& datapoints() noexcept;
    DatapointPoller& polling() noexcept;
    CommandService& commands() noexcept;
    LogService& logs() noexcept;
    MaintenanceService& maintenance() noexcept;
    EventBus& events() noexcept;

    RawProtocol& raw(); // escape hatch, deliberately not the default API
};
```

### 8.2 Why `connect()` succeeds only at Fountain `RUNNING`

A framework user expects:

```cpp
if (client.connect()) {
    client.datapoints().read(...);
}
```

If `connect()` already returns after WSS, control requests that follow immediately can be ignored by the firmware, because `fp_session.c` accepts `dp_write`, `command`, `log_*` only in the `running` state.

Therefore:

```text
connect success = TCP + TLS + WS + hello + hello_ack + session proof + ota decision
```

### 8.3 Builder vs. setters

For maximum simplicity, the setter sequence is supported:

```cpp
Client client{endpoint};
client.security().set_tls(...);
client.security().set_hmac(...);
auto r = client.connect();
```

For server-side/immutable configuration, a builder can be offered in addition:

```cpp
auto client = Client::builder(endpoint)
    .with_tls(...)
    .with_hmac(...)
    .with_reconnect(...)
    .build();
```

After `connect()`, security parameters must not be changed silently. Setters then return `InvalidState` or require an explicit reconnect.

---

## 9. Security API

### 9.1 TLS and HMAC are separate security domains

TLS/mTLS:

- encrypts the transport;
- validates the server certificate/CA;
- authenticates with a client certificate.

Fountain HMAC:

- authenticates control messages;
- binds device ID, KID, nonces and sequence to the session;
- protects against replay.

API:

```cpp
client.security().set_tls(
    TlsCredentials::mutual_tls(
        ca_file,
        client_certificate,
        client_private_key
    )
);

client.security().set_hmac(
    HmacCredentials::from_file(
        "1",
        hmac_key_file
    )
);
```

### 9.2 No silent "insecure"

The current code supports `verify_peer=false` and a `verify_hostname="auto"` mode that performs no hostname check for IP addresses.

For a framework API, the security intent should be explicit:

```cpp
enum class EndpointIdentityPolicy {
    VerifyDnsName,
    VerifyCertificateChainOnly, // deliberately for local IP + private CA
};
```

`VerifyCertificateChainOnly` is legitimate for the local DHCP/IP situation, but must not arise silently from a heuristic.

Insecure development settings belong under an explicit namespace/flag:

```cpp
UnsafeTlsOptions
```

and must not be the default.

### 9.3 Backend credentials

```cpp
class CredentialProvider {
public:
    virtual ~CredentialProvider() = default;

    virtual Result<HmacKey> resolve(
        std::string_view device_id,
        std::string_view kid
    ) = 0;
};
```

Important:

- multiple devices;
- key rotation;
- multiple KIDs;
- vault/DB;
- no key in logs;
- zeroise key material in memory where possible.

---

## 10. Datapoint catalog: the most important API decision

### 10.1 No strings by default

Not:

```cpp
client.datapoints().read("Fon_Current_Pressure");
```

as the primary API.

Instead:

```cpp
#include <fountainer/datapoints/generated.hpp>

auto value = client.datapoints().read(dp::Fon_Current_Pressure);
```

### 10.2 Generation from `dp_list.def`

`dp_list.def` already contains:

```text
name
type
access
persistence
NVS id
default
min
max
deadband
UI annotations
```

The C++ framework should automatically produce `generated.hpp` from this at release/build time.

No second, manually maintained datapoint catalog.

### 10.3 Generated C++ type

Example:

```cpp
template<
    typename T,
    Access A,
    Persistence P
>
struct Datapoint {
    using value_type = T;

    DatapointId id;
    std::string_view wire_name;
    ValueConstraint<T> constraint;
    DatapointMetadata metadata;
};
```

Generated:

```cpp
namespace fountainer::dp {

inline constexpr Datapoint<
    float,
    Access::ReadOnly,
    Persistence::Volatile
> Fon_Current_Pressure {
    DatapointId::Fon_Current_Pressure,
    "Fon_Current_Pressure",
    {},
    {
        .unit = "bar",
        .decimals = 2,
        .deadband = 0.05
    }
};

inline constexpr Datapoint<
    float,
    Access::ReadWrite,
    Persistence::Nvs
> Fon_Min_Pressure {
    DatapointId::Fon_Min_Pressure,
    "Fon_Min_Pressure",
    Range<float>{0.0f, 10.0f},
    {
        .unit = "bar",
        .decimals = 2
    }
};

}
```

### 10.4 Compile-time write safety

It should not be possible to write an RO datapoint by accident.

With C++20 concepts:

```cpp
template<typename DP>
concept WritableDatapoint =
    DP::access == Access::ReadWrite ||
    DP::access == Access::WriteOnly;

template<WritableDatapoint DP>
Result<WriteResult> write(
    const DP& datapoint,
    typename DP::value_type value
);
```

This is then a compile error:

```cpp
client.datapoints().write(
    dp::Device_SW_Version,
    "fake"
);
```

### 10.5 Keeping a dynamic API in addition

Tools/GUI/backend sometimes need runtime names:

```cpp
auto r = client.datapoints().read("Fon_Current_Pressure");
```

For this:

```cpp
using DatapointValue = std::variant<
    bool,
    std::uint8_t,
    std::uint16_t,
    std::uint32_t,
    std::uint64_t,
    std::int8_t,
    std::int16_t,
    std::int32_t,
    float,
    std::string
>;
```

The dynamic API is a second layer, not the default API.

---

## 11. `DatapointManager`

### 11.1 Responsibility

The manager owns:

1. access to the datapoint catalog;
2. read/write operations;
3. the cache;
4. readback processing;
5. processing of pushed `dp_report` messages;
6. staging/commit for configuration editors;
7. subscriptions.

It owns **no timer logic** for cyclic polling. That is the responsibility of `DatapointPoller`.

### 11.2 Direct operations

```cpp
auto p = dps.read(dp::Fon_Current_Pressure);

auto snapshot = dps.read(
    dp::Fon_Current_Pressure,
    dp::Fon_Current_State,
    dp::Fon_Relay_Output
);

auto all = dps.read_all();

auto wr = dps.write(
    dp::Fon_Event_Label,
    std::uint8_t{7}
);
```

### 11.3 Batch write

```cpp
DatapointWriteSet changes;

changes
    .set(dp::Fon_Min_Pressure, 2.1f)
    .set(dp::Fon_Max_Pressure, 3.6f)
    .set(dp::Fon_Report_Interval, std::uint16_t{10});

auto result = dps.write(changes);
```

This corresponds directly to the atomic semantics of `dp_write_batch()`.

### 11.4 Making use of the readback

After a successful write, `task_com_apply_dp_write()` automatically produces a `readback`.

Therefore:

```text
write()
-> dp_write
-> dp_write_result.readback
-> update cache
```

No immediately following `dp_read` is needed.

### 11.5 Cache API

The terminology should clearly distinguish between network and cache.

Recommended:

```cpp
read(dp)      // network
cached(dp)    // local cache only
stage(dp, v)  // local desired change
commit()      // write staged values atomically
discard()     // drop the staging
```

An API in which `get()` sometimes generates network traffic is not recommended.

Cache value:

```cpp
template<typename T>
struct CachedDatapoint {
    T value;
    std::chrono::steady_clock::time_point received_at;
    DatapointSource source;
    DataQuality quality;
    std::optional<std::uint32_t> report_sequence;
};
```

Sources:

```cpp
enum class DatapointSource {
    ExplicitRead,
    PeriodicPoll,
    UnsolicitedReport,
    WriteReadback
};
```

Quality:

```cpp
enum class DataQuality {
    Unknown,
    Good,
    Stale,
    Invalid
};
```

### 11.6 Staging/commit for GUIs

```cpp
dps.stage(dp::Fon_Min_Pressure, 2.1f);
dps.stage(dp::Fon_Max_Pressure, 3.6f);

if (dps.has_staged_changes()) {
    auto result = dps.commit();
}
```

For configuration dialogs this is cleaner than writing every UI edit immediately.

### 11.7 Constraints

Single-value constraints are pre-validated on the client side:

- type;
- min/max;
- string length `< 64`.

Firmware validation nevertheless remains authoritative.

Cross-field constraints are likewise represented from a shared schema or a generated validator, but must never replace firmware validation.

Currently relevant examples:

```text
AlertLow < MinPressure < MaxPressure < AlertHigh
MinOnTime < MaxOnTime
DryRunDetectTime < MaxOnTime
```

---

## 12. Reading all datapoints completely

### 12.1 Firmware peculiarity

The protocol describes an empty `names` list as a full snapshot.

For an empty list, however, the local integration does:

```c
dp_report_full_noreset(dp_out);
```

and this function returns only `VOLATILE` datapoints.

Locally, therefore, only **53 of 104** datapoints are returned.

### 12.2 Framework behaviour

`read_all()` must therefore not be implemented as:

```cpp
read({});
```

Instead:

```text
DatapointCatalog::all()
-> all 104 wire names
-> explicit dp_read
```

With the current 104 names, the request size is still within the local 4096-byte frame.

### 12.3 Long-term firmware fix

The cleanest correction to the specification would be for a `dp_read` with `names=[]` to actually return all datapoints locally as well, without changing the cloud on-change baseline in the process.

Until then, `read_all()` encapsulates the difference.

---

## 13. `DatapointPoller`

### 13.1 A class of its own, no timer per datapoint

Not:

```text
104 datapoints
-> 104 timers
-> 104 independent requests
```

Instead:

```text
one scheduler
-> collect due datapoints
-> group by deadline/interval
-> generate one or a few dp_read requests
```

### 13.2 Public API

```cpp
using namespace std::chrono_literals;

auto& poll = client.polling();

poll.every(
    1s,
    dp::Fon_Current_Pressure,
    dp::Fon_Current_State,
    dp::Fon_Relay_Output
);

poll.every(
    5s,
    dp::System_RSSI,
    dp::System_Uptime
);

poll.once(
    dp::Device_Serial_Number,
    dp::Device_SW_Version,
    dp::Device_HW_Version
);

poll.disable(dp::Network_Password);

poll.start();
```

### 13.3 Defaults

In addition:

```cpp
poll.start_defaults();
```

The generated descriptors contain a **client recommendation** for the poll class. This poll recommendation is not firmware semantics and should live in a separate client metadata file or a generatable overlay configuration, so that `dp_list.def` is not mixed with desktop policy.

Recommended classes:

```cpp
enum class PollClass {
    Realtime,
    Status,
    Config,
    OnConnect,
    Disabled
};
```

Defaults:

```text
Realtime: 1 s
Status:   5 s
Config:   60 s
OnConnect: once
Disabled: never automatically
```

For pressure visualisation, `Realtime` can be lowered to 250–500 ms.

### 13.4 Request coalescing

If the following are due at time `t`:

```text
Pressure 1 s
State    1 s
Relay    1 s
RSSI     5 s
```

**one** request is generated:

```json
{
  "type": "dp_read",
  "names": [
    "Fon_Current_Pressure",
    "Fon_Current_State",
    "Fon_Relay_Output",
    "System_RSSI"
  ]
}
```

### 13.5 Rate-limit budget

The poller should not claim the entire firmware capacity of 5 frames/s for itself.

Recommended internal policy:

```cpp
PollBudget {
    .steady_state_requests_per_second = 4,
    .burst = 8
}
```

This leaves capacity for:

- user writes;
- commands;
- log retrieval;
- keepalive;
- retries.

### 13.6 Priority queue

```cpp
enum class OperationPriority {
    SafetyControl,
    InteractiveControl,
    InteractiveRead,
    LogTransfer,
    Polling,
    Background
};
```

Example:

```text
set_state(Off)    SafetyControl
dp_write          InteractiveControl
user read()       InteractiveRead
poll read         Polling
```

A pump-off command must not wait behind a polling queue.

### 13.7 No backlog

If a 1 s poll is still in flight, a second identical poll is not appended.

Internally:

```text
due + same datapoint already in-flight
-> coalesce/skip
```

Statistics:

```cpp
struct PollStats {
    std::uint64_t cycles;
    std::uint64_t requests;
    std::uint64_t coalesced_points;
    std::uint64_t skipped_inflight;
    std::uint64_t missed_deadlines;
};
```

### 13.8 Drift

The next deadline is computed from the planned time grid, not from "response time + interval".

In the event of a severe delay, missed cycles are **not made up**, but skipped.

### 13.9 Push + poll hybrid

Cloud Fountain can use `heartbeat`, periodic `dp_report` and `fill_changes`.

Local sessions currently have these disabled.

The manager processes both cases in the same way:

```text
poll reply dp_report ----+
                         |
unsolicited dp_report ---+--> DatapointManager cache
```

This allows the backend to work push-first later, while the local client works poll-first.

---

## 14. Subscription API

Subscriptions refer to **cache/datapoint changes**, not necessarily to a single wire protocol feature.

```cpp
auto token = client.datapoints().subscribe(
    dp::Fon_Current_Pressure,
    [](const DatapointChange<float>& c) {
        // c.old_value
        // c.value
        // c.source
        // c.received_at
    }
);
```

The return value is an RAII token:

```cpp
Subscription token;
```

The destructor unsubscribes automatically.

Global subscription:

```cpp
auto all = client.datapoints().subscribe_all(
    [](const AnyDatapointChange& c) {
        telemetry_sink(c);
    }
);
```

Callbacks must never be executed while internal manager mutexes are held.

---

## 15. Command API

Wire strings do not belong in application code.

### 15.1 Normal operations

```cpp
client.commands().set_state(FountainState::Off);
client.commands().set_state(FountainState::Auto);
client.commands().restart_pump();
client.commands().turn_on_for(30s);
client.commands().reboot();
```

On the firmware side, `turn_on_duration` works in 30-second steps. The C++ API accepts `std::chrono::seconds` and validates/converts.

### 15.2 Separating diagnostic commands

The examined firmware state additionally contains:

```text
wd_fault
link_fault
```

`link_fault` is intercepted in `task_com_apply_command()` and deliberately does not live in the device layer `command.c`.

These operations do not belong next to normal pump control:

```cpp
client.maintenance().diagnostics().inject_watchdog_fault(...);
client.maintenance().diagnostics().force_poor_link(...);
```

Optionally,

```cpp
ClientOptions::enable_test_commands
```

can be used to enable them explicitly.

### 15.3 Command Result

```cpp
struct CommandResult {
    std::string command;
    CommandStatus status;
    std::optional<RemoteError> error;
    std::optional<std::chrono::seconds> retry_after;
    DatapointSnapshot readback;

    bool applied() const noexcept;
};
```

A remote `rejected` is not the same as a transport error.

---

## 16. Log API

### 16.1 High-Level

```cpp
auto batch = client.logs().read({
    .since_sequence = 0,
    .minimum_level = LogLevel::Debug,
    .max_records = 64
});

auto previous = client.logs().read_previous({
    .minimum_level = LogLevel::Info
});

auto all = client.logs().read_all();

auto ack = client.logs().ack_previous(boot_id);
```

### 16.2 Automatic pagination

`read_all()` paginates internally.

Important: because of the byte budget, `task_com_fill_log_batch()` can serialise fewer records than were originally read from the ring, while `next_seq` describes the global ring state.

For the next page after a truncated batch, the sequence of the **last record actually received** is therefore used, not `next_seq` blindly.

### 16.3 Frame size

Firmware budget:

```text
normal: 24,000 Byte
poor link: 4,000 Byte
max_records: 128
```

Recommendation for C++ WSS RX:

```text
64 KiB
```

### 16.4 Log command datapoint

`Log_Command` remains fully supported as a datapoint, but the more convenient API is:

```cpp
client.logs().clear_runtime();
client.logs().ack_previous(...);
client.logs().flush();
```

This makes dangerous/destructive operations semantically visible.

---

## 17. OTA API

### 17.1 Handshake OTA decision

After `hello_ack`, the device sends a signed `ota_check`.

The controller needs a policy:

```cpp
class OtaPolicy {
public:
    virtual OtaDecision check(
        const DeviceInfo& device,
        const OtaCheck& check
    ) = 0;
};
```

Local app:

```cpp
NoUpdatePolicy
```

Backend:

```cpp
DatabaseOtaPolicy
```

### 17.2 Decision type

```cpp
using OtaDecision = std::variant<
    NoUpdate,
    OtaAvailable
>;
```

### 17.3 Local mode

Since `local_protocol.c` deliberately leaves `on_ota` as `NULL`, the local `Client` should always answer `ota_none` by default.

A complete OTA workflow belongs in the backend/cloud profile, provided the firmware side is wired up for it.

---

## 18. Event API

```cpp
client.events().on_connection_state(...);
client.events().on_heartbeat(...);
client.events().on_device_alert(...);
client.events().on_ota_status(...);
client.events().on_protocol_warning(...);
```

Alternatively, typed:

```cpp
auto sub = client.events().subscribe<DeviceAlert>(
    [](const DeviceAlert& alert) { ... }
);
```

`dp_report` is consumed primarily by the `DatapointManager`, but can additionally be offered as a raw/diagnostic event.

Unknown future message types:

```cpp
client.raw().on_unknown_message(...)
```

instead of a disconnect.

---

## 19. Result/error model

### 19.1 No exception-only design

Network errors are expected runtime conditions and should be handleable as values.

```cpp
template<typename T>
using Result = expected<T, Error>;
```

With C++20 this can be a small `expected` implementation of our own; with C++23, `std::expected`.

### 19.2 Error domains

```cpp
enum class ErrorDomain {
    Configuration,
    Dns,
    Tcp,
    Tls,
    WebSocket,
    Protocol,
    Authentication,
    Validation,
    Timeout,
    Disconnected,
    RateLimit,
    Remote,
    Cancelled,
    Internal
};
```

```cpp
struct Error {
    ErrorDomain domain;
    ErrorCode code;
    std::string message;

    bool retryable;
    std::optional<std::string> operation;
    std::optional<std::string> datapoint;
    std::optional<std::string> remote_detail;
};
```

### 19.3 Handling remote rejection separately

Transport successful, device answers:

```json
{
  "status": "rejected",
  "errors": {
    "Foo": "out_of_range"
  }
}
```

is **not a connection error**.

Therefore:

```cpp
Result<WriteResult>
```

where:

```cpp
write_result.applied() == false
```

is possible.

### 19.4 Timeout

Never:

```text
null JSON = timeout or disconnect
```

Instead:

```cpp
ErrorCode::RequestTimeout
ErrorCode::Disconnected
```

---

## 20. Request Dispatcher

Every request needs its own metadata:

```cpp
struct RequestContext {
    RequestId id;
    MessageType request_type;
    SmallSet<MessageType> expected_responses;
    TimePoint deadline;
    OperationPriority priority;
    Completion completion;
};
```

Dispatcher tasks:

- generate `msg_id`;
- check permitted response types;
- correlate `in_reply_to`;
- request timeout;
- cancellation;
- disconnect of all open requests;
- metrics;
- queue priority;
- rate-limit budget.

A global request timer is removed.

---

## 21. Keepalive and reconnect

### 21.1 Two keepalive levels

1. WebSocket ping/pong for transport detection.
2. Fountain text frame for local firmware activity.

Local recommendation:

```text
Fountain keepalive every 240 s
```

e.g.:

```cpp
dp_read(["System_Uptime"])
```

If polling is active anyway, no additional keepalive is generated.

### 21.2 Reconnect

Reconnect remains the library's responsibility.

```cpp
ReconnectPolicy {
    .enabled = true,
    .initial_delay = 1s,
    .max_delay = 60s,
    .authentication_delay = 300s,
    .jitter = true
};
```

After a reconnect:

```text
Handshake
-> RUNNING
-> OnConnect datapoints
-> optional read_all()/selected resync
-> poller continues
```

### 21.3 Cache during disconnect

Values are not deleted, but set to `Stale`.

This lets a GUI display the last value and at the same time recognise that it is not current.

---

## 22. Transport abstraction and backend reuse

```cpp
class ITextTransport {
public:
    virtual ~ITextTransport() = default;

    virtual void async_send(
        std::string frame,
        SendCompletion completion
    ) = 0;

    virtual void close(CloseReason reason) = 0;

    virtual void set_receive_handler(ReceiveHandler) = 0;
    virtual void set_close_handler(CloseHandler) = 0;
};
```

Implementations:

```text
BeastWssDialerTransport
AcceptedBeastWssTransport
FakeTransport
```

The protocol core knows no DNS, TLS or socket types.

### Backend

```text
Incoming WSS connection
-> AcceptedWssTransport
-> FountainControllerSession
-> CredentialProvider(device_id, kid)
-> DeviceSession
-> same datapoint/command/log domain layer
```

A `DeviceRegistry` can later offer:

```cpp
auto device = registry.device(device_id);

device.datapoints().cached(dp::Fon_Current_Pressure);
device.commands().set_state(FountainState::Off);
```

This keeps the semantics almost identical between the local client app and the backend.

---

## 23. Threading/executor model

### 23.1 Core

All socket/session operations are executed on a serial executor/strand.

### 23.2 Convenience Client

By default, `Client` can own an IO thread of its own.

This makes blocking convenience calls work:

```cpp
client.connect();
client.datapoints().read(...);
```

without the user having to manage `io_context.run()` themselves.

### 23.3 Advanced Mode

Backend:

```cpp
Client client{endpoint, external_executor};
```

or the core directly.

### 23.4 Callback Dispatch

It should optionally be possible to move callbacks onto an application executor.

Qt adapter:

```text
core callback
-> queued invoke
-> Qt main thread
-> signal
```

No Qt dependency in the core.

---

## 24. API for Qt

Optional adapter package:

```cpp
class QtFountainClient : public QObject {
    Q_OBJECT
public:
    ...

signals:
    void connected(ConnectionInfo);
    void disconnected(FountainError);
    void datapointChanged(QString name, QVariant value);
    void deviceAlert(DeviceAlert);
};
```

For a strongly typed C++ application, however, the core API remains preferred.

---

## 25. Test concept via the public API

The integration test should **use the same API as the later application**.

No special JSON sequence as the primary test path.

### 25.1 Safe Integration Test

1. Connect via mTLS/WSS.
2. Validate `hello/hello_ack/ota_check/ota_none`.
3. `read_all()` with 104 explicit names.
4. Save all 45 RW baseline values.
5. Put the pump into a safe state (`Off`).
6. Write non-destructive RW groups atomically.
7. Check `dp_write_result.status`, `errors`, `warning`, `readback`.
8. Restore the baseline.
9. Compare the final readback against the baseline.
10. Read logs.
11. Read previous logs, but do not delete/acknowledge them automatically.
12. Negative tests.
13. Test reconnect/keepalive.

### 25.2 Negative tests

At least:

```text
unknown_name
read_only
type_mismatch
out_of_range
too_long
constraint_violation
auth failure
wrong response type
request timeout
disconnect during request
replay
```

### 25.3 Destructive/hardware test separately

Only when explicitly enabled:

```text
Network_Save = 2  reboot
Network_Save = 3  restore backup
Network_Save = 4  trial reboot
Log_Command = 1   clear runtime log
Log_Command = 2   ack previous boot
command reboot
command wd_fault
command link_fault
Pump-on/manual behaviour
OTA
```

### 25.4 Restore Guard

Recommended:

```cpp
DatapointRestoreGuard restore{
    client.datapoints(),
    writable_selection
};
```

At a normal end of test and on exception/error paths, the baseline is restored as far as possible.

---

## 26. Writable datapoints: test matrix

| Writable datapoint | Type | Persistence | Min | Max | Test strategy |
|---|---:|---|---:|---:|---|
| `Fon_Fault_Ack` | `U8` | VOLATILE | `0.0` | `1.0` | Safe: write `0`; functional fault ack only in the lab. |
| `Fon_Event_Label` | `U8` | VOLATILE | `0.0` | `7.0` | Change the value and then restore the baseline. |
| `Fon_Pressure_Manual` | `BOOL` | VOLATILE | `NAN` | `NAN` | Change only while the pump is safely switched off; in the safe test, alternatively a same-value write. |
| `Fon_Pressure_Value` | `F32` | VOLATILE | `0.0` | `100.0` | Change only while the pump is safely switched off; in the safe test, alternatively a same-value write. |
| `Fon_Min_Pressure` | `F32` | NVS | `0.0` | `10.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Max_Pressure` | `F32` | NVS | `0.0` | `10.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Alert_High_Pressure` | `F32` | NVS | `0.0` | `12.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Alert_Low_Pressure` | `F32` | NVS | `0.0` | `10.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Min_On_Time` | `U16` | NVS | `0.0` | `3600.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Max_On_Time` | `U16` | NVS | `10.0` | `65535.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Dry_Run_Detect_Time` | `U16` | NVS | `1.0` | `3600.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Dry_Run_Min_Rise` | `U16` | NVS | `0.0` | `10000.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Check_Valve_Timeout` | `U16` | NVS | `1.0` | `3600.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Pressure_Drop_Rate` | `U16` | NVS | `0.0` | `65535.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Report_Interval` | `U16` | NVS | `1.0` | `3600.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Sensor_Offset` | `I16` | NVS | `-5000.0` | `5000.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Sensor_Scale` | `F32` | NVS | `NAN` | `NAN` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Sensor_Range_Bar` | `F32` | NVS | `0.1` | `100.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Min_Off_Time` | `U16` | NVS | `0.0` | `3600.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Filter_Alpha` | `F32` | NVS | `0.01` | `1.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Stable_Slope` | `F32` | NVS | `0.001` | `1.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Max_Starts_Per_Hour` | `U8` | NVS | `1.0` | `16.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Hand_Min_Pressure` | `F32` | NVS | `0.0` | `100.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Hand_Max_Pressure` | `F32` | NVS | `0.0` | `100.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Tank_Min_Pressure` | `F32` | NVS | `0.0` | `100.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Tank_Max_Pressure` | `F32` | NVS | `0.0` | `100.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Hand_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Tank_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Unknown_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Flow_K_Hand` | `F32` | NVS | `0.0` | `1000.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Fon_Flow_K_Tank` | `F32` | NVS | `0.0` | `1000.0` | Set to a valid alternative value in an atomic configuration batch, check the readback, then restore the baseline atomically. |
| `Network_SSID` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_Password` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_Server` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_Server_Port` | `U16` | NVS | `1.0` | `65535.0` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_DHCP` | `BOOL` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_IP_Address` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_Subnetmask` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Network_Gateway` | `STR` | NVS | `NAN` | `NAN` | Safe test: write the current value again; real mutation only in an isolated network test environment. |
| `Net_PS_Override` | `U8` | NVS | `0.0` | `2.0` | Write an alternative value 0/1/2 and then restore. |
| `Log_Enabled` | `BOOL` | NVS | `NAN` | `NAN` | Write an alternative value, check the readback, restore the baseline. |
| `Log_Runtime_Level` | `U8` | NVS | `0.0` | `5.0` | Write an alternative value, check the readback, restore the baseline. |
| `Log_Flash_Level` | `U8` | NVS | `0.0` | `5.0` | Write an alternative value, check the readback, restore the baseline. |
| `Network_Save` | `U8` | VOLATILE | `0.0` | `4.0` | `1` for the safe persist path; `2/3/4` exclusively in the destructive test. |
| `Log_Command` | `U8` | VOLATILE | `0.0` | `3.0` | `3` (force flush; currently a compatible no-op) in the safe test; `1/2` only as destructive diagnostics. |

---

## 27. Polling and datapoint catalog

The following poll class is a **client design recommendation**, not a firmware requirement.

| Datapoint | Type | Access | Persistence | Default | Min | Max | Recommended poll class |
|---|---:|---|---|---:|---:|---:|---|
| `Device_Serial_Number` | `U64` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — once after a successful Fountain session |
| `Device_HW_Version` | `STR` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — once after a successful Fountain session |
| `Device_SW_Version` | `STR` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — once after a successful Fountain session |
| `Device_Build_Version` | `U64` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — once after a successful Fountain session |
| `System_Temperature` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Utilization` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Memory_Free` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Min_Memory_Free` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Largest_Free_Block` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Flash_Free` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_RSSI` | `I8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Uptime` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Min_Stack_Free` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Reconnect_Count` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Reset_Reason` | `ENUM` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Power_Mode` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_Event_Drops` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Net_Link_Score` | `U8` | RO | VOLATILE | `100` | `NAN` | `NAN` | Status — 5 s |
| `Net_Link_State` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Net_Session_Drops` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Net_Send_Fail_Count` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Net_Offline_Seconds` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Net_Last_Offline_S` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Ambient_Temperature` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Ambient_Humidity` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Current_Pressure` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Sensor_Voltage_mV` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Current_State` | `ENUM` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Relay_Output` | `BOOL` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Run_Time` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Cycles_Total` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Remaining_Time` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Pressure_Filtered` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Pressure_Slope` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Demand_State` | `ENUM` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Anomaly_Score` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Event_Duration` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Est_Flow_L_Min` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Est_Volume_Total` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Fault_Code` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Starts_Per_Hour` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Sensor_Err_Count` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Sensor_Noise_mV` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Fault_Ack` | `U8` | RW | VOLATILE | `0` | `0.0` | `1.0` | Status — 5 s |
| `Fon_Event_Label` | `U8` | RW | VOLATILE | `0` | `0.0` | `7.0` | Status — 5 s |
| `Fon_Pressure_Manual` | `BOOL` | RW | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Pressure_Value` | `F32` | RW | VOLATILE | `0` | `0.0` | `100.0` | Realtime — 1 s default; 250–500 ms if needed |
| `Fon_Min_Pressure` | `F32` | RW | NVS | `2.0` | `0.0` | `10.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Max_Pressure` | `F32` | RW | NVS | `3.5` | `0.0` | `10.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Alert_High_Pressure` | `F32` | RW | NVS | `4.5` | `0.0` | `12.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Alert_Low_Pressure` | `F32` | RW | NVS | `0.3` | `0.0` | `10.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Min_On_Time` | `U16` | RW | NVS | `30` | `0.0` | `3600.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Max_On_Time` | `U16` | RW | NVS | `300` | `10.0` | `65535.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Dry_Run_Detect_Time` | `U16` | RW | NVS | `30` | `1.0` | `3600.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Dry_Run_Min_Rise` | `U16` | RW | NVS | `100` | `0.0` | `10000.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Check_Valve_Timeout` | `U16` | RW | NVS | `10` | `1.0` | `3600.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Pressure_Drop_Rate` | `U16` | RW | NVS | `500` | `0.0` | `65535.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Report_Interval` | `U16` | RW | NVS | `10` | `1.0` | `3600.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Sensor_Offset` | `I16` | RW | NVS | `0` | `-5000.0` | `5000.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Sensor_Scale` | `F32` | RW | NVS | `1.0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Sensor_Range_Bar` | `F32` | RW | NVS | `34.47` | `0.1` | `100.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Min_Off_Time` | `U16` | RW | NVS | `30` | `0.0` | `3600.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Filter_Alpha` | `F32` | RW | NVS | `0.1` | `0.01` | `1.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Stable_Slope` | `F32` | RW | NVS | `0.02` | `0.001` | `1.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Max_Starts_Per_Hour` | `U8` | RW | NVS | `10` | `1.0` | `16.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Hand_Min_Pressure` | `F32` | RW | NVS | `1.7` | `0.0` | `100.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Hand_Max_Pressure` | `F32` | RW | NVS | `2.0` | `0.0` | `100.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Tank_Min_Pressure` | `F32` | RW | NVS | `1.2` | `0.0` | `100.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Tank_Max_Pressure` | `F32` | RW | NVS | `1.6` | `0.0` | `100.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Hand_Max_Duration` | `U16` | RW | NVS | `20` | `1.0` | `1440.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Tank_Max_Duration` | `U16` | RW | NVS | `12` | `1.0` | `1440.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Unknown_Max_Duration` | `U16` | RW | NVS | `10` | `1.0` | `1440.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Flow_K_Hand` | `F32` | RW | NVS | `0` | `0.0` | `1000.0` | Config — 60 s; update from the readback immediately after a write |
| `Fon_Flow_K_Tank` | `F32` | RW | NVS | `0` | `0.0` | `1000.0` | Config — 60 s; update from the readback immediately after a write |
| `Network_SSID` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Network_Password` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Disabled — read only explicitly; sensitive value |
| `Network_Server` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Network_Server_Port` | `U16` | RW | NVS | `8443` | `1.0` | `65535.0` | Config — 60 s; update from the readback immediately after a write |
| `Network_DHCP` | `BOOL` | RW | NVS | `1` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Network_IP_Address` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Network_Subnetmask` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Network_Gateway` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Net_PS_Override` | `U8` | RW | NVS | `0` | `0.0` | `2.0` | Config — 60 s; update from the readback immediately after a write |
| `Backup_DHCP` | `BOOL` | RO | NVS | `1` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_IP_Address` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_Subnetmask` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_Gateway` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_Server` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_Server_Port` | `U16` | RO | NVS | `8443` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_SSID` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Backup_Password` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Disabled — read only explicitly; sensitive value |
| `Log_Enabled` | `BOOL` | RW | NVS | `1` | `NAN` | `NAN` | Config — 60 s; update from the readback immediately after a write |
| `Log_Runtime_Level` | `U8` | RW | NVS | `3` | `0.0` | `5.0` | Config — 60 s; update from the readback immediately after a write |
| `Log_Flash_Level` | `U8` | RW | NVS | `2` | `0.0` | `5.0` | Config — 60 s; update from the readback immediately after a write |
| `Network_Save` | `U8` | RW | VOLATILE | `0` | `0.0` | `4.0` | Disabled — command datapoint; do not poll |
| `Network_Trial_State` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Config — 60 s |
| `Log_Next_Seq` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Dropped` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Dropped_Flash` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Prev_Boot_Available` | `BOOL` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Command` | `U8` | RW | VOLATILE | `0` | `0.0` | `3.0` | Disabled — command datapoint; do not poll |
| `System_WD_Last_Channel` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_WD_Last_Checkpoint` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_WD_Reboot_Count` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |

---

## 28. Example: complete application

```cpp
#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

#include <chrono>
#include <iostream>

using namespace std::chrono_literals;
using namespace fountainer;

int main()
{
    Client client{
        Endpoint{
            .host = "192.168.1.120",
            .port = 4443,
            .path = "/ws",
            .subprotocol = "fountain"
        }
    };

    client.security().set_tls(
        TlsCredentials::mutual_tls(
            "ca.crt.pem",
            "client.crt.pem",
            "client.key.pem",
            EndpointIdentityPolicy::VerifyCertificateChainOnly
        )
    );

    client.security().set_hmac(
        HmacCredentials::from_file(
            "1",
            "device.hmac"
        )
    );

    client.options().reconnect = {
        .enabled = true,
        .initial_delay = 1s,
        .max_delay = 60s
    };

    auto connection = client.connect();
    if (!connection) {
        std::cerr << connection.error().message << '\n';
        return 1;
    }

    std::cout
        << "device=" << connection->device_id
        << " fw=" << connection->firmware_version
        << '\n';

    auto all = client.datapoints().read_all();
    if (!all) {
        std::cerr << all.error().message << '\n';
        return 1;
    }

    auto alarm_subscription = client.events().subscribe<DeviceAlert>(
        [](const DeviceAlert& alert) {
            std::cerr
                << "alert " << alert.code
                << ": " << alert.detail
                << '\n';
        }
    );

    auto pressure_subscription =
        client.datapoints().subscribe(
            dp::Fon_Current_Pressure,
            [](const DatapointChange<float>& c) {
                std::cout << "pressure=" << c.value << '\n';
            }
        );

    auto& poll = client.polling();

    poll.every(
        1s,
        dp::Fon_Current_Pressure,
        dp::Fon_Current_State,
        dp::Fon_Relay_Output
    );

    poll.every(
        5s,
        dp::System_RSSI,
        dp::System_Uptime,
        dp::Fon_Fault_Code
    );

    poll.every(
        60s,
        dp::Fon_Min_Pressure,
        dp::Fon_Max_Pressure
    );

    poll.start();

    auto wr = client.datapoints().write(
        dp::Fon_Event_Label,
        std::uint8_t{7}
    );

    if (!wr) {
        std::cerr << wr.error().message << '\n';
    } else if (!wr->applied()) {
        for (const auto& error : wr->errors) {
            std::cerr
                << error.datapoint << ": "
                << error.reason << '\n';
        }
    }

    // GUI/event loop or app lifetime ...

    client.disconnect();
}
```

---

## 29. Example: configuration editor

```cpp
auto& dps = client.datapoints();

auto cfg = dps.read(
    dp::Fon_Min_Pressure,
    dp::Fon_Max_Pressure,
    dp::Fon_Alert_Low_Pressure,
    dp::Fon_Alert_High_Pressure
);

if (!cfg)
    return;

dps.stage(dp::Fon_Min_Pressure, 2.1f);
dps.stage(dp::Fon_Max_Pressure, 3.6f);

auto validation = dps.validate_staged();

if (!validation)
    show_validation_errors(validation.error());

auto commit = dps.commit();

if (!commit)
    show_transport_error(commit.error());
else if (!commit->applied())
    show_device_rejection(*commit);
```

---

## 30. Example: backend

The backend accepts the TCP/TLS/WebSocket connection, but from Fountain upwards it uses the same controller core:

```cpp
void on_websocket_accepted(AcceptedSocket socket)
{
    auto transport =
        std::make_shared<AcceptedWssTransport>(
            std::move(socket)
        );

    auto session =
        controller_sessions.create(
            transport,
            credential_provider,
            ota_policy
        );

    session->on_ready(
        [this](DeviceSession device) {
            registry.attach(std::move(device));
        }
    );
}
```

After that:

```cpp
auto device = registry.device("esp32-a1b2...");

auto pressure =
    device.datapoints().cached(
        dp::Fon_Current_Pressure
    );
```

---

## 31. Version and schema management

### 31.1 Datapoints

`generated.hpp` receives metadata:

```cpp
inline constexpr std::string_view datapoint_schema_hash = "...";
inline constexpr std::size_t datapoint_count = 104;
```

### 31.2 Wire Messages

The `fountain_msgs` for C++ are also generated from the same Fountain protocol source, not maintained by hand in parallel.

### 31.3 Optional future handshake

In the long term, an optional field would make sense:

```json
{
  "dp_schema_hash": "...",
  "message_schema_version": "..."
}
```

This allows the client to detect a catalog mismatch on connect.

Until then, the behaviour for unknown datapoints must remain tolerant.

---

## 32. Observability

Library logging should be structured and optional.

Events/metrics:

```text
connections_total
reconnects_total
auth_failures
request_timeouts
requests_in_flight
poll_requests
poll_points_coalesced
rate_limit_deferrals
rx_bytes
tx_bytes
unknown_messages
dp_updates
write_rejections
log_records_received
```

The application can inject a logger:

```cpp
client.set_logger(logger);
```

No secrets:

```text
no HMAC key
no private key
no Network_Password
no complete auth envelopes at INFO
```

---

## 33. API compatibility and migration of the current `src`

### Phase 1 — Extract the core

Take over from the existing code:

```text
auth.cpp
canonical.cpp
envelope.cpp
FountainSession State Machine
```

New:

```text
ITextTransport
RequestDispatcher
Result/Error
Message type validation
```

### Phase 2 — Beast transport

`WssClient` becomes an implementation of `ITextTransport`.

`ConnectionManager` is integrated into the `Client` lifecycle layer.

### Phase 3 — Generated datapoint catalog

From `dp_list.def`:

```text
generated.hpp
DatapointId
Descriptor table
typed constants
```

### Phase 4 — DatapointManager

- `read`;
- `read_all`;
- `write`;
- batch;
- cache;
- readback;
- subscription.

### Phase 5 — Poller

- default classes;
- coalescing;
- rate budget;
- keepalive;
- reconnect resync.

### Phase 6 — Commands/Logs/Events

JSON sequences are removed from the core.

### Phase 7 — Backend Adapter

- accepted transport;
- CredentialProvider;
- DeviceRegistry;
- OtaPolicy.

### Phase 8 — Test Runner

The existing `sequence` can be kept as a separate CLI/test tool:

```text
fountainer-test-runner
```

but not as the primary library API.

---

## 34. Design decisions that are deliberately not recommended

### 34.1 Datapoint name as an `enum class` without a type

Not sufficient:

```cpp
enum class Datapoint {
    Fon_Current_Pressure,
    Fon_Min_Pressure
};
```

This loses the C++ data type.

### 34.2 `std::map<std::string, json>` as the normal API

That is fine as a raw escape hatch, but not as the framework surface.

### 34.3 Polling in the `DatapointManager`

The manager is meant to manage state. Scheduling is a responsibility of its own.

### 34.4 104 timers

Unnecessarily complex, not rate-limit-friendly.

### 34.5 `get()` with hidden network access

Getters must be predictable.

### 34.6 Automatic write on property assignment

Not:

```cpp
client.datapoints().Fon_Min_Pressure = 2.1f;
```

Network operations should remain visible.

### 34.7 Exceptions for every device rejection

Remote rejections are normal protocol results and not an exceptional program state.

### 34.8 Qt in the core

Prevents clean backend reuse.

---

## 35. Recommended public API — consolidated overview

```cpp
namespace fountainer {

class Client {
public:
    explicit Client(Endpoint);

    SecurityConfiguration& security();
    ClientOptions& options();

    Result<ConnectionInfo> connect();
    void async_connect(ConnectCompletion);

    Result<void> disconnect();

    ClientState state() const;
    bool ready() const;

    DatapointManager& datapoints();
    DatapointPoller& polling();
    CommandService& commands();
    LogService& logs();
    MaintenanceService& maintenance();
    EventBus& events();

    RawProtocol& raw();
};

class DatapointManager {
public:
    template<typename DP>
    Result<typename DP::value_type> read(DP);

    template<typename... DP>
    Result<DatapointSnapshot> read(DP...);

    Result<DatapointSnapshot> read(DatapointSelection);
    Result<DatapointSnapshot> read_all();

    template<typename DP>
    std::optional<CachedDatapoint<typename DP::value_type>>
    cached(DP) const;

    template<WritableDatapoint DP>
    Result<WriteResult>
    write(DP, typename DP::value_type);

    Result<WriteResult> write(const DatapointWriteSet&);

    template<WritableDatapoint DP>
    Result<void> stage(DP, typename DP::value_type);

    Result<ValidationReport> validate_staged() const;
    Result<WriteResult> commit();
    void discard_staged();

    template<typename DP, typename Callback>
    Subscription subscribe(DP, Callback&&);

    Subscription subscribe_all(AnyDatapointCallback);
};

class DatapointPoller {
public:
    template<typename... DP>
    void every(std::chrono::milliseconds, DP...);

    template<typename... DP>
    void once(DP...);

    template<typename... DP>
    void disable(DP...);

    void set_class_interval(PollClass, std::chrono::milliseconds);
    void start_defaults();

    void start();
    void pause();
    void resume();
    void stop();

    PollStats stats() const;
};

class CommandService {
public:
    Result<CommandResult> set_state(FountainState);
    Result<CommandResult> turn_on_for(std::chrono::seconds);
    Result<CommandResult> restart_pump();
    Result<CommandResult> reboot();
};

class LogService {
public:
    Result<LogBatch> read(LogReadOptions);
    Result<LogBatch> read_previous(LogReadOptions);
    Result<std::vector<LogRecord>> read_all(LogReadOptions = {});
    Result<LogAckResult> ack_previous(std::uint32_t boot_id);

    Result<void> clear_runtime();
    Result<void> flush();
};

class MaintenanceService {
public:
    DiagnosticsService& diagnostics();
    OtaService& ota();
};

}
```

---

## 36. Prioritised decisions

### Must-have before a first framework version

1. `Client` as a real API instead of `Application + config + sequence`.
2. `Result/Error` instead of `null` JSON.
3. Generated datapoint catalog.
4. Typed `read/write`.
5. `DatapointManager` + cache.
6. `DatapointPoller`.
7. Per-request deadline/correlation.
8. Expected response types.
9. Fountain-ready as connect success.
10. 64 KiB RX for log batches.
11. Fountain-level keepalive.
12. Prioritisation of control over polling.
13. `read_all()` with explicit datapoint names.
14. Command/log domain API.
15. Event API.

### Should-have

1. Staging/commit.
2. typed subscriptions.
3. Backend `CredentialProvider`.
4. accepted transport.
5. Qt adapter.
6. Schema hash.
7. Metrics.
8. Request cancellation.

### Later

1. Coroutines adapter.
2. persistent local cache.
3. pluggable telemetry sink.
4. richer device registry.
5. OTA backend service.
6. schema negotiation.

---

## 37. Concluding assessment

The Fountain protocol itself is well suited to a framework API, because it already has several properties that are valuable in industrial/IoT interfaces:

- explicit read/write operations;
- atomic writes;
- readback;
- datapoint metadata;
- signed control messages;
- request correlation;
- push reports;
- commands;
- logs;
- OTA;
- alerts.

The biggest piece of rework is therefore **not the wire protocol**, but the C++ abstraction on top of it.

The recommended model combines:

- the direct read/write ergonomics of libmodbus;
- the session/subscription principles of open62541;
- the connection/callback/reconnect patterns of Paho;
- the separation of low-level process loop and convenience layer from Azure IoT;
- the security/connection-configuration patterns of modern IoT SDKs.

The core of the future developer experience is:

```text
Client
  -> Security
  -> connect
  -> DatapointManager
  -> Poller/Subscriptions
  -> Commands/Logs/Maintenance
```

and **not**:

```text
JSON Config
  -> Protocol Handler
  -> String Message Type
  -> JSON Body
  -> Callback
  -> Log Output
```

If this boundary is implemented consistently, the same Fountain domain layer can be used both for a local LXQt/Qt application and for a later multi-device backend.

---

## 38. References to established APIs

The following primary documentation was consulted for the API comparison:

- open62541 Client API: https://open62541.org/doc/master/client.html
- open62541 Client Subscriptions: https://open62541.org/doc/v1.4.4/client_subscriptions.html
- open62541 project/features: https://open62541.org/doc/v1.5.0/
- libmodbus Reference: https://libmodbus.org/reference/
- libmodbus `modbus_read_registers`: https://libmodbus.org/reference/modbus_read_registers/
- libmodbus `modbus_write_registers`: https://libmodbus.org/reference/modbus_write_registers/
- libmodbus Error Recovery: https://libmodbus.org/reference/modbus_set_error_recovery/
- Eclipse Paho C++ `async_client`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1async__client.html
- Eclipse Paho C++ `connect_options`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1connect__options.html
- Eclipse Paho C++ `ssl_options`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1ssl__options.html
- Azure IoT C SDK Low-Level Device Client: https://azure.github.io/azure-iot-sdk-c/iothub__device__client__ll_8h.html
- Azure IoT Middleware / low-level vs. convenience explanation: https://azure.github.io/azure-iot-middleware-freertos/md_docs_azure_iot_c_sdk_port.html
- AWS IoT Device SDK overview: https://docs.aws.amazon.com/iot/latest/developerguide/iot-sdks.html
- AWS IoT MQTT/Device SDK communication: https://docs.aws.amazon.com/iot/latest/developerguide/mqtt.html
