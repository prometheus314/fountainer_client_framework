// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Architecture model (Structurizr DSL, C4) of the fountainer_client_framework:
// system context, containers and components of the library. Derived from the
// code (include/fountainer, src, apps, examples, tools).
workspace "fountainer_client_framework" "C++23 framework for local Fountain protocol access to Fountainer devices." {

    model {
        user = person "User / tool" "Technician, developer or a program (CLI, GUI, backend service) that reads, configures or controls a device."

        device = softwareSystem "Fountainer device" "ESP32-S3 running the Fountainer firmware; local maintenance port (WSS, port 4443, path /ws, mTLS, subprotocol fountain), Fountain DEVICE role." "Hardware"
        server = softwareSystem "Fountainer-Server" "Cloud backend; the device's peer in normal operation and reference implementation of the protocol (fountain_proto)." "External"

        framework = softwareSystem "Framework-based application" "fountainer_client_framework and the programs built on it; plays the Fountain CONTROLLER role." {
            library = container "fountainer library" "fountainer_core (asio-free: protocol, datapoints, services) + fountainer_client (Beast WSS transport, client facade, IO thread)." "C++23, static libraries" {
                facade = component "Client facade" "Client, Client::Builder, RawProtocol: lifecycle, reconnect backoff, IO thread, synchronous/asynchronous API." "client.hpp"
                services = component "Domain services" "CommandService, LogService, MaintenanceService/Diagnostics, EventBus." "commands.hpp, logs.hpp, maintenance.hpp, events.hpp"
                datapoints = component "Datapoints" "Generated catalog, codec, DatapointManager (cache, staging, subscriptions), DatapointPoller, constraints, RestoreGuard." "datapoints/"
                protocol = component "Protocol" "ControllerSession (handshake, proof, signature, anti-replay), RequestDispatcher (priorities, rate budget, deadlines), envelope, META table." "protocol/"
                security = component "Security" "TLS credentials, HMAC keys, CredentialProvider, lock while connected." "security.hpp"
                transport = component "Transport" "ITextTransport/dialer abstraction and WssTransport (Boost.Beast + OpenSSL)." "transport/"
                config = component "Configuration" "Loads and validates the JSON configuration (for the CLI and tools)." "config.hpp"
                logging = component "Logging" "Category logger with level filter and replaceable sink." "logging/"
            }
            cli = container "fountainer-cli" "Command-line tool: info, read, write, watch, logs, command, raw, script." "C++23"
            examples = container "Examples" "simple_client, polling_client, config_editor and the tutorial example example_class." "C++23"
            tools = container "Python tools" "generate_datapoints.py (catalog from dp_list.def), fake_device.py (emulated device), integration_test.sh, fuzz_maintenance.py." "Python 3, Bash"
        }

        # System context
        user -> framework "reads, configures and controls devices with"
        framework -> device "Fountain v2.2 (dp_read, dp_write, command, log_*)" "WSS + mTLS, Port 4443"
        device -> server "Normal operation: Fountain protocol to the cloud" "WSS"
        framework -> server "mirrors protocol and HMAC auth (golden vector); tools use fountain_proto"

        # Container
        user -> cli "operates"
        user -> examples "reads / runs"
        cli -> library "uses public API"
        examples -> library "uses public API"
        tools -> library "generates datapoints/generated.hpp"
        tools -> cli "integration test against fake_device.py"
        tools -> server "imports fountain_proto"
        library -> device "Fountain v2.2" "WSS + mTLS"

        # Components
        cli -> config "loads configuration"
        cli -> facade "connects, reads, writes"
        examples -> facade "connects, reads, writes"
        facade -> services "provides"
        facade -> datapoints "provides, drives poller"
        facade -> protocol "one session per connection"
        facade -> transport "opens connections (DialerFactory)"
        facade -> security "validates and locks"
        services -> datapoints "Log_Command, Network_Save"
        services -> protocol "command, log_read"
        datapoints -> protocol "dp_read, dp_write"
        protocol -> security "keys via CredentialProvider"
        protocol -> logging "warnings"
        transport -> security "TLS context"
        transport -> logging "connection events"
        transport -> device "text frames" "WSS + mTLS"
    }

    views {
        systemContext framework "SystemContext" {
            include *
            autolayout lr
            description "Who uses the framework and which systems it talks to."
        }

        container framework "Container" {
            include *
            autolayout lr
            description "Library, programs and tools of the repository."
        }

        component library "Components" {
            include *
            autolayout lr
            description "Building blocks of the fountainer library and their dependencies."
        }

        styles {
            element "Person" {
                background #08427b
                color #ffffff
                shape Person
            }
            element "Software System" {
                background #1168bd
                color #ffffff
            }
            element "Container" {
                background #438dd5
                color #ffffff
            }
            element "Component" {
                background #85bbf0
                color #000000
            }
            element "External" {
                background #999999
                color #ffffff
            }
            element "Database" {
                shape Cylinder
            }
            element "Hardware" {
                background #6b6b6b
                color #ffffff
            }
        }
    }
}
