// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Architekturmodell (Structurizr DSL, C4) des fountainer_client_framework:
// Systemkontext, Container und Komponenten der Bibliothek. Aus dem Code
// abgeleitet (include/fountainer, src, apps, examples, tools).
workspace "fountainer_client_framework" "C++23-Framework fuer den lokalen Fountain-Protokollzugriff auf Fountainer-Geraete." {

    model {
        user = person "Anwender / Werkzeug" "Techniker, Entwickler oder ein Programm (CLI, GUI, Backend-Dienst), das ein Geraet liest, konfiguriert oder steuert."

        device = softwareSystem "Fountainer-Geraet" "ESP32-S3 mit Fountainer-Firmware; lokaler Wartungsport (WSS, Port 4443, Pfad /ws, mTLS, Subprotocol fountain), Rolle Fountain-DEVICE." "Hardware"
        server = softwareSystem "Fountainer-Server" "Cloud-Backend; Gegenstelle des Geraets im Normalbetrieb und Referenzimplementierung des Protokolls (fountain_proto)." "Extern"

        framework = softwareSystem "Framework-basierte Anwendung" "fountainer_client_framework und darauf aufbauende Programme; spielt die Fountain-CONTROLLER-Rolle." {
            library = container "fountainer-Bibliothek" "fountainer_core (asio-frei: Protokoll, Datenpunkte, Dienste) + fountainer_client (Beast-WSS-Transport, Client-Fassade, IO-Thread)." "C++23, statische Bibliotheken" {
                facade = component "Client-Fassade" "Client, Client::Builder, RawProtocol: Lebenszyklus, Reconnect-Backoff, IO-Thread, synchrone/asynchrone API." "client.hpp"
                services = component "Domaenendienste" "CommandService, LogService, MaintenanceService/Diagnostics, EventBus." "commands.hpp, logs.hpp, maintenance.hpp, events.hpp"
                datapoints = component "Datenpunkte" "Generierter Katalog, Codec, DatapointManager (Cache, Staging, Subscriptions), DatapointPoller, Constraints, RestoreGuard." "datapoints/"
                protocol = component "Protokoll" "ControllerSession (Handshake, Proof, Signatur, Anti-Replay), RequestDispatcher (Prioritaeten, Rate-Budget, Deadlines), Envelope, META-Tabelle." "protocol/"
                security = component "Sicherheit" "TLS-Credentials, HMAC-Schluessel, CredentialProvider, Sperre waehrend der Verbindung." "security.hpp"
                transport = component "Transport" "ITextTransport/Dialer-Abstraktion und WssTransport (Boost.Beast + OpenSSL)." "transport/"
                config = component "Konfiguration" "JSON-Konfiguration laden und validieren (fuer CLI und Werkzeuge)." "config.hpp"
                logging = component "Logging" "Kategorie-Logger mit Level-Filter und austauschbarem Sink." "logging/"
            }
            cli = container "fountainer-cli" "Kommandozeilenwerkzeug: info, read, write, watch, logs, command, raw, script." "C++23"
            examples = container "Beispiele" "simple_client, polling_client, config_editor und das Lehrbeispiel example_class." "C++23"
            tools = container "Python-Tools" "generate_datapoints.py (Katalog aus dp_list.def), fake_device.py (emuliertes Geraet), integration_test.sh, fuzz_maintenance.py." "Python 3, Bash"
        }

        # Systemkontext
        user -> framework "liest, konfiguriert und steuert Geraete mit"
        framework -> device "Fountain v2.2 (dp_read, dp_write, command, log_*)" "WSS + mTLS, Port 4443"
        device -> server "Normalbetrieb: Fountain-Protokoll zur Cloud" "WSS"
        framework -> server "spiegelt Protokoll und HMAC-Auth (Golden Vector); Tools nutzen fountain_proto"

        # Container
        user -> cli "bedient"
        user -> examples "liest / startet"
        cli -> library "nutzt Public API"
        examples -> library "nutzt Public API"
        tools -> library "erzeugt datapoints/generated.hpp"
        tools -> cli "Integrationstest gegen fake_device.py"
        tools -> server "importiert fountain_proto"
        library -> device "Fountain v2.2" "WSS + mTLS"

        # Komponenten
        cli -> config "laedt Konfiguration"
        cli -> facade "verbindet, liest, schreibt"
        examples -> facade "verbindet, liest, schreibt"
        facade -> services "stellt bereit"
        facade -> datapoints "stellt bereit, treibt Poller"
        facade -> protocol "eine Session pro Verbindung"
        facade -> transport "oeffnet Verbindungen (DialerFactory)"
        facade -> security "prueft und sperrt"
        services -> datapoints "Log_Command, Network_Save"
        services -> protocol "command, log_read"
        datapoints -> protocol "dp_read, dp_write"
        protocol -> security "Schluessel ueber CredentialProvider"
        protocol -> logging "Warnungen"
        transport -> security "TLS-Kontext"
        transport -> logging "Verbindungsereignisse"
        transport -> device "Textframes" "WSS + mTLS"
    }

    views {
        systemContext framework "Systemkontext" {
            include *
            autolayout lr
            description "Wer nutzt das Framework und mit welchen Systemen spricht es."
        }

        container framework "Container" {
            include *
            autolayout lr
            description "Bibliothek, Programme und Werkzeuge des Repositories."
        }

        component library "Komponenten" {
            include *
            autolayout lr
            description "Bausteine der fountainer-Bibliothek und ihre Abhaengigkeiten."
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
            element "Extern" {
                background #999999
                color #ffffff
            }
            element "Datenbank" {
                shape Cylinder
            }
            element "Hardware" {
                background #6b6b6b
                color #ffffff
            }
        }
    }
}
