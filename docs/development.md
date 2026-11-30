# Developer notes

Supplement to `README.md`: architecture, tests in detail and typical
extensions.

## Architecture

```mermaid
graph LR
  linkStyle default fill:#ffffff

  subgraph diagram ["System Context View: Framework-based application"]
    style diagram fill:#ffffff,stroke:#ffffff

    1["<div style='font-weight: bold'>User / tool</div><div style='font-size: 70%; margin-top: 0px'>[Person]</div><div style='font-size: 80%; margin-top:10px'>Technician, developer or a<br />program (CLI, GUI, backend<br />service) that reads,<br />configures or controls a<br />device.</div>"]
    style 1 fill:#08427b,stroke:#052e56,color:#ffffff
    2["<div style='font-weight: bold'>Fountainer device</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>ESP32-S3 running the<br />Fountainer firmware; local<br />maintenance port (WSS, port<br />4443, path /ws, mTLS,<br />subprotocol fountain),<br />Fountain DEVICE role.</div>"]
    style 2 fill:#6b6b6b,stroke:#4a4a4a,color:#ffffff
    3["<div style='font-weight: bold'>Fountainer-Server</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>Cloud backend; the device's<br />peer in normal operation and<br />reference implementation of<br />the protocol<br />(fountain_proto).</div>"]
    style 3 fill:#999999,stroke:#6b6b6b,color:#ffffff
    4["<div style='font-weight: bold'>Framework-based application</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>fountainer_client_framework<br />and the programs built on<br />it; plays the Fountain<br />CONTROLLER role.</div>"]
    style 4 fill:#1168bd,stroke:#0b4884,color:#ffffff

    1-. "<div>reads, configures and<br />controls devices with</div><div style='font-size: 70%'></div>" .->4
    4-. "<div>Fountain v2.2 (dp_read,<br />dp_write, command, log_*)</div><div style='font-size: 70%'>[WSS + mTLS, Port 4443]</div>" .->2
    2-. "<div>Normal operation: Fountain<br />protocol to the cloud</div><div style='font-size: 70%'>[WSS]</div>" .->3
    4-. "<div>mirrors protocol and HMAC<br />auth (golden vector); tools<br />use fountain_proto</div><div style='font-size: 70%'></div>" .->3

  end
```

*Figure 1 – System context: a user or program uses a framework-based
application that talks to the Fountainer device through the local maintenance
port (WSS + mTLS). The Fountainer server is the device's peer in normal
operation and provides the protocol reference.*

```mermaid
graph LR
  linkStyle default fill:#ffffff

  subgraph diagram ["Container View: Framework-based application"]
    style diagram fill:#ffffff,stroke:#ffffff

    1["<div style='font-weight: bold'>User / tool</div><div style='font-size: 70%; margin-top: 0px'>[Person]</div><div style='font-size: 80%; margin-top:10px'>Technician, developer or a<br />program (CLI, GUI, backend<br />service) that reads,<br />configures or controls a<br />device.</div>"]
    style 1 fill:#08427b,stroke:#052e56,color:#ffffff
    2["<div style='font-weight: bold'>Fountainer device</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>ESP32-S3 running the<br />Fountainer firmware; local<br />maintenance port (WSS, port<br />4443, path /ws, mTLS,<br />subprotocol fountain),<br />Fountain DEVICE role.</div>"]
    style 2 fill:#6b6b6b,stroke:#4a4a4a,color:#ffffff
    3["<div style='font-weight: bold'>Fountainer-Server</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>Cloud backend; the device's<br />peer in normal operation and<br />reference implementation of<br />the protocol<br />(fountain_proto).</div>"]
    style 3 fill:#999999,stroke:#6b6b6b,color:#ffffff

    subgraph 4 ["Framework-based application"]
      style 4 fill:#ffffff,stroke:#0b4884,color:#0b4884

      14["<div style='font-weight: bold'>fountainer-cli</div><div style='font-size: 70%; margin-top: 0px'>[Container: C++23]</div><div style='font-size: 80%; margin-top:10px'>Command-line tool: info,<br />read, write, watch, logs,<br />command, raw, script.</div>"]
      style 14 fill:#438dd5,stroke:#2e6295,color:#ffffff
      15["<div style='font-weight: bold'>Examples</div><div style='font-size: 70%; margin-top: 0px'>[Container: C++23]</div><div style='font-size: 80%; margin-top:10px'>simple_client,<br />polling_client, config_editor<br />and the tutorial example<br />example_class.</div>"]
      style 15 fill:#438dd5,stroke:#2e6295,color:#ffffff
      16["<div style='font-weight: bold'>Python tools</div><div style='font-size: 70%; margin-top: 0px'>[Container: Python 3, Bash]</div><div style='font-size: 80%; margin-top:10px'>generate_datapoints.py<br />(catalog from dp_list.def),<br />fake_device.py (emulated<br />device),<br />integration_test.sh,<br />fuzz_maintenance.py.</div>"]
      style 16 fill:#438dd5,stroke:#2e6295,color:#ffffff
      5["<div style='font-weight: bold'>fountainer library</div><div style='font-size: 70%; margin-top: 0px'>[Container: C++23, static libraries]</div><div style='font-size: 80%; margin-top:10px'>fountainer_core (asio-free:<br />protocol, datapoints,<br />services) + fountainer_client<br />(Beast WSS transport, client<br />facade, IO thread).</div>"]
      style 5 fill:#438dd5,stroke:#2e6295,color:#ffffff
    end

    2-. "<div>Normal operation: Fountain<br />protocol to the cloud</div><div style='font-size: 70%'>[WSS]</div>" .->3
    1-. "<div>operates</div><div style='font-size: 70%'></div>" .->14
    1-. "<div>reads / runs</div><div style='font-size: 70%'></div>" .->15
    14-. "<div>uses public API</div><div style='font-size: 70%'></div>" .->5
    15-. "<div>uses public API</div><div style='font-size: 70%'></div>" .->5
    16-. "<div>generates<br />datapoints/generated.hpp</div><div style='font-size: 70%'></div>" .->5
    16-. "<div>integration test against<br />fake_device.py</div><div style='font-size: 70%'></div>" .->14
    16-. "<div>imports fountain_proto</div><div style='font-size: 70%'></div>" .->3
    5-. "<div>Fountain v2.2</div><div style='font-size: 70%'>[WSS + mTLS]</div>" .->2

  end
```

*Figure 2 – Containers: the library is the core; `fountainer-cli` and the
examples build on its public API. The Python tools generate the datapoint
catalog and emulate the device for integration tests.*

```mermaid
graph LR
  linkStyle default fill:#ffffff

  subgraph diagram ["Component View: Framework-based application - fountainer library"]
    style diagram fill:#ffffff,stroke:#ffffff

    2["<div style='font-weight: bold'>Fountainer device</div><div style='font-size: 70%; margin-top: 0px'>[Software System]</div><div style='font-size: 80%; margin-top:10px'>ESP32-S3 running the<br />Fountainer firmware; local<br />maintenance port (WSS, port<br />4443, path /ws, mTLS,<br />subprotocol fountain),<br />Fountain DEVICE role.</div>"]
    style 2 fill:#6b6b6b,stroke:#4a4a4a,color:#ffffff

    subgraph 4 ["Framework-based application"]
      style 4 fill:#ffffff,stroke:#0b4884,color:#0b4884

      subgraph 5 ["fountainer library"]
        style 5 fill:#ffffff,stroke:#2e6295,color:#2e6295

        10["<div style='font-weight: bold'>Security</div><div style='font-size: 70%; margin-top: 0px'>[Component: security.hpp]</div><div style='font-size: 80%; margin-top:10px'>TLS credentials, HMAC keys,<br />CredentialProvider, lock<br />while connected.</div>"]
        style 10 fill:#85bbf0,stroke:#5d82a8,color:#000000
        11["<div style='font-weight: bold'>Transport</div><div style='font-size: 70%; margin-top: 0px'>[Component: transport/]</div><div style='font-size: 80%; margin-top:10px'>ITextTransport/dialer<br />abstraction and WssTransport<br />(Boost.Beast + OpenSSL).</div>"]
        style 11 fill:#85bbf0,stroke:#5d82a8,color:#000000
        12["<div style='font-weight: bold'>Configuration</div><div style='font-size: 70%; margin-top: 0px'>[Component: config.hpp]</div><div style='font-size: 80%; margin-top:10px'>Loads and validates the JSON<br />configuration (for the CLI<br />and tools).</div>"]
        style 12 fill:#85bbf0,stroke:#5d82a8,color:#000000
        13["<div style='font-weight: bold'>Logging</div><div style='font-size: 70%; margin-top: 0px'>[Component: logging/]</div><div style='font-size: 80%; margin-top:10px'>Category logger with level<br />filter and replaceable sink.</div>"]
        style 13 fill:#85bbf0,stroke:#5d82a8,color:#000000
        6["<div style='font-weight: bold'>Client facade</div><div style='font-size: 70%; margin-top: 0px'>[Component: client.hpp]</div><div style='font-size: 80%; margin-top:10px'>Client, Client::Builder,<br />RawProtocol: lifecycle,<br />reconnect backoff, IO thread,<br />synchronous/asynchronous API.</div>"]
        style 6 fill:#85bbf0,stroke:#5d82a8,color:#000000
        7["<div style='font-weight: bold'>Domain services</div><div style='font-size: 70%; margin-top: 0px'>[Component: commands.hpp, logs.hpp, maintenance.hpp, events.hpp]</div><div style='font-size: 80%; margin-top:10px'>CommandService, LogService,<br />MaintenanceService/Diagnostics,<br />EventBus.</div>"]
        style 7 fill:#85bbf0,stroke:#5d82a8,color:#000000
        8["<div style='font-weight: bold'>Datapoints</div><div style='font-size: 70%; margin-top: 0px'>[Component: datapoints/]</div><div style='font-size: 80%; margin-top:10px'>Generated catalog, codec,<br />DatapointManager (cache,<br />staging, subscriptions),<br />DatapointPoller, constraints,<br />RestoreGuard.</div>"]
        style 8 fill:#85bbf0,stroke:#5d82a8,color:#000000
        9["<div style='font-weight: bold'>Protocol</div><div style='font-size: 70%; margin-top: 0px'>[Component: protocol/]</div><div style='font-size: 80%; margin-top:10px'>ControllerSession (handshake,<br />proof, signature,<br />anti-replay),<br />RequestDispatcher<br />(priorities, rate budget,<br />deadlines), envelope, META<br />table.</div>"]
        style 9 fill:#85bbf0,stroke:#5d82a8,color:#000000
      end

      14["<div style='font-weight: bold'>fountainer-cli</div><div style='font-size: 70%; margin-top: 0px'>[Container: C++23]</div><div style='font-size: 80%; margin-top:10px'>Command-line tool: info,<br />read, write, watch, logs,<br />command, raw, script.</div>"]
      style 14 fill:#438dd5,stroke:#2e6295,color:#ffffff
      15["<div style='font-weight: bold'>Examples</div><div style='font-size: 70%; margin-top: 0px'>[Container: C++23]</div><div style='font-size: 80%; margin-top:10px'>simple_client,<br />polling_client, config_editor<br />and the tutorial example<br />example_class.</div>"]
      style 15 fill:#438dd5,stroke:#2e6295,color:#ffffff
    end

    14-. "<div>loads configuration</div><div style='font-size: 70%'></div>" .->12
    14-. "<div>connects, reads, writes</div><div style='font-size: 70%'></div>" .->6
    15-. "<div>connects, reads, writes</div><div style='font-size: 70%'></div>" .->6
    6-. "<div>provides</div><div style='font-size: 70%'></div>" .->7
    6-. "<div>provides, drives poller</div><div style='font-size: 70%'></div>" .->8
    6-. "<div>one session per connection</div><div style='font-size: 70%'></div>" .->9
    6-. "<div>opens connections<br />(DialerFactory)</div><div style='font-size: 70%'></div>" .->11
    6-. "<div>validates and locks</div><div style='font-size: 70%'></div>" .->10
    7-. "<div>Log_Command, Network_Save</div><div style='font-size: 70%'></div>" .->8
    7-. "<div>command, log_read</div><div style='font-size: 70%'></div>" .->9
    8-. "<div>dp_read, dp_write</div><div style='font-size: 70%'></div>" .->9
    9-. "<div>keys via CredentialProvider</div><div style='font-size: 70%'></div>" .->10
    9-. "<div>warnings</div><div style='font-size: 70%'></div>" .->13
    11-. "<div>TLS context</div><div style='font-size: 70%'></div>" .->10
    11-. "<div>connection events</div><div style='font-size: 70%'></div>" .->13
    11-. "<div>text frames</div><div style='font-size: 70%'>[WSS + mTLS]</div>" .->2

  end
```

*Figure 3 – Components of the library: the client facade wires up services,
datapoints, protocol session and transport. Protocol and datapoints know
nothing about sockets (`fountainer_core`); only the transport uses
Boost.Beast/OpenSSL (`fountainer_client`).*

The source of the diagrams is `architecture/workspace.dsl` (Structurizr DSL).
After changing it, export to Mermaid with the Structurizr CLI
(`export -w workspace.dsl -f mermaid`) and paste the result into the blocks
above.

## Tests

- **Unit tests** (`test/`, Catch2, 247 test cases): no network and no device.
  The complete client runs over `test/support/fake_transport.hpp`
  (`FakeDevice` plays the device side including the HMAC proof); the WSS
  transport is tested against an in-process server with certificates
  generated at runtime. Every public function has at least one test.
- **Catalog drift test**: compares `generated.hpp` with the firmware's
  `dp_list.def` if `../fountainer_firmware` sits next to this repository
  (or `-DFOUNTAINER_DP_LIST_DEF=<path>`); skipped otherwise.
- **Integration test** `bash tools/integration_test.sh`: CLI in a container
  against `tools/fake_device.py`.
- **Hardware test** `test/hardware/hardware_test.cpp` (target `hardware_test`):
  safe matrix against a real test device, never automatic;
  `bash build.sh --hw config/<test-device>.json`.
  If the firmware is older than the catalog, start the program directly with
  `--allow-missing`: missing datapoints are then only warnings.

The unit tests run **automatically with every build** – even with a plain
`cmake --build`: the target `fountainer_run_tests` is attached to the ALL
target, starts `ctest` after linking and fails the build on a red test.
Disable with `-DFOUNTAINER_RUN_TESTS_ON_BUILD=OFF` (or
`build.sh --no-tests`); by hand: `ctest --test-dir <build> --output-on-failure`.

## Finding your way around the framework

| Path | Contents |
|---|---|
| `include/fountainer/` | Public API: `client.hpp` (entry point), `result.hpp`, `error.hpp`, `security.hpp`, `commands.hpp`, `logs.hpp`, `maintenance.hpp`, `events.hpp` |
| `include/fountainer/datapoints/` | Catalog (`generated.hpp`, generated), codec, manager, poller, constraints, RestoreGuard |
| `include/fountainer/protocol/` | Session, dispatcher, HMAC auth, envelope, message table |
| `include/fountainer/transport/` | Transport abstraction and WSS implementation |
| `src/` | Implementations (same structure) |
| `apps/fountainer-cli/`, `examples/` | Programs on top of the public API |
| `test/`, `test/support/`, `test/hardware/` | Unit tests, fake transport, hardware test |
| `tools/` | Catalog generator, poll policy, fake device, integration/fuzz tests |
| `config/`, `certs/`, `docker/` | Example configurations, certificate notes, container entrypoint |
| `docs/` | Architecture diagrams, API concept |

Entry points: `Client` and `Client::Builder` in `client.hpp`; the services
are reached through `client.datapoints()`, `polling()`, `commands()`, `logs()`,
`maintenance()`, `events()` and `raw()`.

Typical tasks:

- **New datapoint**: add it to `dp_list.def` in the firmware, then run
  `python3 tools/generate_datapoints.py` (check: `--check`). The poll class
  (Realtime/Status/Config/OnConnect/Disabled) is set in
  `tools/client_poll_policy.json`; adjust the count tests in
  `test/test_catalog.cpp`. After that, `dp::<Name>` is available, typed.
- **New command**: add the message to `protocol/fountain_messages.hpp` if
  needed, add a typed method to `CommandService` (`commands.hpp/.cpp`) via
  `async_raw()`, add a test in `test/`.
- **New cross-field rule**: `datapoints/constraints.cpp` (mirror of the
  firmware's `dp_constraints_ok()`) plus a test in `test_constraints.cpp`.
- **New device event**: type in `events.hpp`, parsing in
  `protocol/session.cpp`, forwarding in `client.cpp`.
- **Different transport** (backend, tests): implement
  `ITransportDialer`/`ITextTransport` and plug it in with
  `with_transport_factory()`.

Binding firmware constraints: text frames only, one client at a time, sent
frames at most 4096 bytes, at most 5 frames/s (the dispatcher stays below
that at 4/s), idle timeout 300 s without a received frame (the poller sends
a keepalive after 240 s of silence), `read_all()` always queries all names
explicitly. Background: `design/api_concept_client.md`.
