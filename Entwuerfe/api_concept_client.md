# API Concept — C++ Client für Fountain / ESP32-S3

**Dateiname:** `api_conept_client.md`  
**Stand:** 2026-08-16  
**Bewertete Artefakte:** `src.tar.gz` (C++-Client) und `fountainer.tar.gz` (ESP32-S3-Firmware)  
**Ziel:** Eine langlebige, ergonomische C++-API für lokale Wartungs-/Client-Anwendungen, die denselben Fountain-Protokollkern später auch in Server-/Backend-Anwendungen wiederverwenden kann.

---

## 1. Executive Summary

Der vorhandene C++-Code ist eine brauchbare technische Basis für TLS/WSS, Fountain-Handshake, HMAC-Authentisierung, Reconnect und einfache Request/Response-Sequenzen. Als **Framework-API** ist er jedoch noch zu transport- und testprogrammorientiert:

- die öffentliche Anwendung arbeitet indirekt über Konfigurationsdatei und `sequence`;
- Datenpunkte sind zur Laufzeit weitgehend String/JSON-getrieben;
- Antworten werden häufig geloggt statt als typisierte Domänenobjekte an die Anwendung geliefert;
- ein `pending_`-Mechanismus existiert, die darüberliegende Schicht verwendet aber einen gemeinsamen Request-Timer und ist faktisch sequenziell;
- Timeout/Disconnect werden über `null`-JSON signalisiert;
- spontane `dp_report`, `device_alert`, `heartbeat` und `ota_status` werden nicht in einen verwalteten Zustand überführt;
- es gibt keinen Datenpunktkatalog auf der Clientseite, keinen Cache, keinen Polling-Scheduler und keine stabile High-Level-API;
- die aktuelle HMAC-Konfiguration ist auf genau ein Gerät/KID/Key zugeschnitten und damit für ein Backend nicht ausreichend.

Das Ziel sollte eine **mehrschichtige API** sein:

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

Die wesentliche Designentscheidung lautet:

> **Transport, Fountain-Protokoll, Datenpunktmodell und Anwendungs-API dürfen nicht dieselbe Klasse sein.**

Die normale Entwicklererfahrung soll so aussehen:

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
    // Transport-/Protokollfehler bzw. Remote-Rejection behandeln
}
```

Für kontinuierliche Werte:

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

Die Anwendung liest anschließend aus dem verwalteten Cache:

```cpp
auto cached = client.datapoints().cached(dp::Fon_Current_Pressure);
```

oder registriert einen typisierten Callback:

```cpp
auto subscription = client.datapoints().subscribe(
    dp::Fon_Current_Pressure,
    [](const DatapointChange<float>& change) {
        update_pressure_view(change.value);
    }
);
```

---

## 2. Quellenlage und Grenzen der Analyse

### 2.1 C++-Archiv `src.tar.gz`

Das Archiv enthält Implementierungsdateien unter `src/`, insbesondere:

- `application.cpp`
- `config.cpp`
- `network/connection_manager.cpp`
- `network/wss_client.cpp`
- `protocol/fountain_protocol_handler.cpp`
- `protocol/fountain_session.cpp`
- `protocol/auth.cpp`
- `protocol/envelope.cpp`
- `security/tls_context.cpp`

Im gelieferten Archiv fehlen die zugehörigen öffentlichen Header und Build-Dateien. Einige Konstanten, etwa `kMaxRxFrameSize`, `kMaxTxFrameSize` und `kMaxTxQueue`, werden deshalb verwendet, ihre konkreten Werte sind aus diesem Archiv aber nicht ableitbar. Die Bewertung der heutigen API erfolgt daher anhand der sichtbaren Implementierung.

### 2.2 Firmware `fountainer.tar.gz`

Die Firmware enthält dagegen die Protokoll- und Datenpunktdefinitionen vollständig genug für eine belastbare Schnittstellenanalyse:

- `components/datapoints/dp_list.def`
- `components/datapoints/datapoints.{h,c}`
- `components/clientside_protocol/include/fountain_msgs.h`
- `components/clientside_protocol/src/fp_session.c`
- `network/local_server/local_protocol.c`
- `network/local_server/local_server.{h,c}`
- `network/local_server/local_rate_limit.h`
- `network/task_com.c`
- `device/command.c`

`dp_list.def` ist ausdrücklich als **Single Source of Truth** für Datenpunkte aufgebaut.

Aktueller Katalog:

- **104 Datenpunkte insgesamt**
- **59 RO**
- **45 RW**
- **53 VOLATILE**
- **47 NVS**
- **4 STATIC**

---

## 3. Tatsächlicher Kommunikationsvertrag der Firmware

### 3.1 Rollen

Eine wichtige Besonderheit:

- Auf Netzwerkebene ist die PC-Anwendung beim lokalen Zugriff **WebSocket-Client**.
- Auf Fountain-Protokollebene bleibt der ESP32 das **Device** und beginnt den Handshake mit `hello`.
- Die PC-Anwendung spielt innerhalb des Fountain-Protokolls die **Controller-/Server-Rolle**.

Das ist für Klassennamen wichtig. Eine interne Klasse `FountainClientSession` wäre missverständlich. Empfohlen:

```text
ControllerSession
FountainControllerSession
```

oder neutral:

```text
FountainSession
```

mit klar dokumentierter Rollenrichtung.

Die High-Level-Klasse darf trotzdem `Client` heißen, weil sie aus Sicht der Desktop-/Backend-Anwendung ein Gerät konsumiert.

### 3.2 Lokaler Transport

Der lokale Server ist:

```text
wss://<device-ip>:4443/ws
WebSocket subprotocol: fountain
mTLS: erforderlich
```

Relevante Firmwaregrenzen:

| Eigenschaft | Firmwarewert |
|---|---:|
| Max. eingehender lokaler Textframe | 4096 Byte |
| RX-Queue | 8 |
| RX-Frame-Pool | 4 × 4096 Byte |
| Rate-Limit Burst | 20 Frames |
| Rate-Limit Refill | 5 Frames/s |
| Rate-Limit Strikes | 3 in 10 s -> Disconnect |
| Idle Timeout | 300 s ohne empfangenen Frame |
| Heartbeat lokal | deaktiviert (`0`) |
| Periodischer `dp_report` lokal | deaktiviert (`0`) |

Daraus folgen API-Anforderungen:

1. Polling-Reads müssen gebündelt werden.
2. Polling darf Control-Nachrichten nicht verdrängen.
3. Ein einzelner Pollingzyklus darf nicht pro Datenpunkt einen Request erzeugen.
4. Der Client muss einen **Fountain-Level-Keepalive** erzeugen.
5. Nur ein WebSocket Ping/Pong reicht lokal nicht aus: `last_activity_us` wird beim Empfang eines WebSocket-Textframes aktualisiert.
6. Der Client sollte für eingehende Antworten mindestens 64 KiB zulassen; Log-Batches können firmwareseitig bis ungefähr 24 KiB Nutzdatenbudget erreichen.

### 3.3 Handshake

Die erwartete Sequenz ist:

```text
ESP/Device                         C++ Controller
    |                                  |
    |----------- hello --------------->|
    |<---------- hello_ack ------------|
    |----------- ota_check ------------>|  signed session proof
    |<---------- ota_none --------------|  lokaler Standard
    |                                  |
    |             RUNNING              |
```

`connect()` auf der High-Level-API gilt **erst dann als erfolgreich**, wenn die Fountain-Session `RUNNING` erreicht hat. Ein erfolgreiches TCP/TLS/WebSocket-Handshake allein darf nicht als `Client::connected()` gelten.

`ConnectionInfo` sollte mindestens enthalten:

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

### 3.4 Protokollnachrichten

| Nachricht | Richtung | Zweck | High-Level-Zuordnung |
|---|---|---|---|
| `hello` | Device -> Controller | Identität/Negotiation | `connect()` intern |
| `hello_ack` | Controller -> Device | Negotiation/Auth | `connect()` intern |
| `protocol_mismatch` | Device -> Controller | kein gemeinsames Protokoll | `ConnectError::ProtocolMismatch` |
| `ota_check` | Device -> Controller | Session-Proof + OTA Query | `connect()` / `OtaPolicy` |
| `ota_none` | Controller -> Device | kein Update | lokaler Standard |
| `ota_available` | Controller -> Device | Update anbieten | Backend/OTA |
| `ota_cancel` | Controller -> Device | OTA abbrechen | Maintenance/OTA |
| `ota_status` | Device -> Controller | OTA Fortschritt | Event |
| `heartbeat` | Device -> Controller | Liveness | Event/State |
| `dp_read` | Controller -> Device | Werte lesen | `DatapointManager::read()` |
| `dp_report` | Device -> Controller | Read-Reply / Push | Cache + Event |
| `dp_write` | Controller -> Device | atomarer Write | `DatapointManager::write()` |
| `dp_write_result` | Device -> Controller | Write-Ergebnis + Readback | `WriteResult` |
| `command` | Controller -> Device | Aktion | `CommandService` |
| `command_result` | Device -> Controller | Ergebnis | `CommandResult` |
| `device_alert` | Device -> Controller | spontaner Alarm | Event |
| `error_report` | Device -> Controller | Fehlerstatus | Event/Raw, derzeit unvollständig verdrahtet |
| `log_read` | Controller -> Device | aktuelle Logs | `LogService` |
| `log_read_prev` | Controller -> Device | vorheriger Boot | `LogService` |
| `log_batch` | Device -> Controller | Logantwort | `LogBatch` |
| `log_ack_prev` | Controller -> Device | vorherige Logs quittieren | `LogService` |
| `log_ack_result` | Device -> Controller | Ack-Ergebnis | `LogAckResult` |

### 3.5 Aktuelle Inkonsistenzen im Protokollmodell

Diese Punkte sollten nicht im C++-Client dauerhaft kaschiert, sondern im Schema korrigiert werden:

1. `dp_write_result` ist im generierten `fountain_msgs.h` nur mit `status`, `errors`, `readback` beschrieben. `task_com_apply_dp_write()` kann zusätzlich `warning="nvs_save_failed"` und `network_save` senden.
2. Die Message-Metatabelle kennt Log-Nachrichten, die generierte Headerdatei enthält aber keine typisierten `fp_log_*` Strukturen.
3. `ota_check` kann semantisch mit `ota_none` **oder** `ota_available` beantwortet werden; ein einzelnes `response`-Feld in Message-Metadaten bildet diese Alternative nur unzureichend ab.
4. `error_report` ist als Antwort auf `get_error_report` beschrieben, ein entsprechender Command/Producer ist im untersuchten Stand nicht konsistent vorhanden.
5. `ota_cancel` ist im Device-Session-Code authentisiert, die tatsächliche Cancellation ist aber mit Kommentar „not implemented“ versehen.
6. Bei lokalen Sessions ist `on_ota == NULL`; ein lokal gesendetes `ota_available` startet somit keinen OTA-Job.

---

## 4. Bewertung des aktuellen C++-Clients

### 4.1 Gute Bestandteile, die erhalten werden sollten

#### TLS/WSS-Schichtung

`TlsContext`, `WssClient` und `ConnectionManager` sind grundsätzlich sinnvoll getrennt.

Positiv:

- TLS >= 1.2;
- CA-Verifikation;
- mTLS Client-Zertifikat + Private Key;
- Prüfung, ob Key und Zertifikat zusammenpassen;
- DNS/TCP/TLS/WS werden als separate Phasen behandelt;
- WebSocket Text-/Binary-Unterscheidung;
- serialisierte TX-Queue;
- Reconnect mit Backoff;
- langsamer Retry bei Authentisierungsfehlern.

Diese Mechanik sollte erhalten, aber hinter einer Transport-Schnittstelle versteckt werden.

#### Fountain-Session

`FountainSession` enthält bereits wichtige Grundlagen:

- frische Nonces pro Verbindung;
- HMAC;
- Anti-Replay;
- Sequenznummern;
- `msg_id`;
- `pending_`-Korrelation;
- State Machine;
- Umgang mit unbekannten Message-Typen.

Das ist ein guter Kandidat für den zukünftigen `core`-Layer.

### 4.2 Hauptprobleme aus Framework-Sicht

#### Problem A: `Application` statt Bibliotheks-API

Der Einstiegspunkt ist aktuell im Wesentlichen:

```text
config file
-> Application
-> ConnectionManager
-> ProtocolHandler
-> sequence
```

Das ist passend für ein Testprogramm, nicht für eine Library.

Eine Qt-App oder ein Backend sollte nicht erst JSON-Konfiguration und Testsequenzen erzeugen müssen.

#### Problem B: String/JSON-getriebene Operationen

Heute:

```cpp
session.request(
    "dp_write",
    {{"dp", {{"Fon_Event_Label", 7}}}},
    callback
);
```

Ziel:

```cpp
client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
```

#### Problem C: Timeout ist kein typisierter Fehler

`expire_request()` ruft den Callback mit leerem/null JSON auf. Dasselbe Muster wird beim Disconnect verwendet.

Ein Framework muss unterscheiden können:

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

#### Problem D: erwarteter Antworttyp wird nicht ausreichend erzwungen

Die Korrelation basiert primär auf `in_reply_to`. Ein Framework sollte für jeden Pending Request zusätzlich eine Menge erlaubter Antworttypen kennen:

```text
dp_read       -> {dp_report}
dp_write      -> {dp_write_result}
command       -> {command_result}
log_read      -> {log_batch}
log_read_prev -> {log_batch}
log_ack_prev  -> {log_ack_result}
ota_check     -> {ota_none, ota_available}
```

#### Problem E: globaler Request-Timer in `FountainProtocolHandler`

Die `FountainSession` besitzt zwar mehrere `pending_` Requests, der Handler besitzt jedoch einen gemeinsamen `request_timer_`.

Das verhindert eine robuste Parallelisierung.

Jeder Pending Request benötigt:

```cpp
struct PendingRequest {
    MessageType request_type;
    SmallSet<MessageType> allowed_responses;
    Deadline deadline;
    CompletionHandler completion;
    CancellationState cancellation;
};
```

#### Problem F: spontane Events werden nur geloggt

`heartbeat`, `dp_report`, `device_alert`, `error_report` und `ota_status` müssen Domänenereignisse werden.

Logging ist Observability, keine API.

#### Problem G: WSS-Connected wird mit Protocol-Ready vermischt

`ConnectionManager::handle_connected()` wird nach dem WebSocket-Handshake aufgerufen. Die Fountain-Session ist zu diesem Zeitpunkt noch nicht authentisiert.

Die High-Level-API braucht getrennte Zustände:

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

#### Problem H: feste HMAC-Identität

Aktuell:

```text
device_id
kid
hmac_key
```

in einer festen Session-Konfiguration.

Ein Backend benötigt:

```cpp
class CredentialProvider {
public:
    virtual Result<HmacKey> resolve(
        std::string_view device_id,
        std::string_view kid
    ) = 0;
};
```

Lokale App:

```text
FixedCredentialProvider
```

Backend:

```text
DatabaseCredentialProvider
VaultCredentialProvider
```

---

## 5. Vergleich mit etablierten APIs

Die Ziel-API sollte keine fremde API kopieren, aber bewährte Muster übernehmen.

### 5.1 open62541 / OPC UA

open62541 ist für dieses Projekt der stärkste konzeptionelle Vergleich.

Relevante Muster:

- explizites Clientobjekt;
- Client-Konfiguration getrennt vom tatsächlichen Connect;
- SecureChannel + Session als getrennte Protokollphasen;
- direkte Read-/Write-Funktionen;
- asynchrone Service Calls;
- Subscriptions/Monitored Items;
- periodisches `run_iterate()` bzw. Housekeeping;
- austauschbare Plattform-/Netzwerkplugins.

Was übernommen werden sollte:

1. **Session-Erfolg ist mehr als Socket-Erfolg.**
2. Direkte `read()`/`write()`-Methoden für häufige Operationen.
3. Batch-Service für mehrere Werte.
4. Subscription-Mechanismus für Änderungen.
5. Transport-/Plattformdetails nicht in der Domänen-API.
6. Klare Statuscodes und kein „null bedeutet Fehler“.

Was nicht übernommen werden muss:

- die vollständige OPC-UA-Komplexität mit NodeIds, Attributes, Browse, Services usw.;
- `Variant` als Standard für jede Anwendung. Fountain besitzt einen kleinen, statisch bekannten Datenpunktkatalog und kann stärker typisiert werden.

### 5.2 libmodbus

libmodbus zeigt die Stärke einer kleinen, vorhersehbaren Geräte-API:

```text
context erzeugen
-> connect
-> read
-> write
-> close
```

Außerdem abstrahiert dieselbe API unterschiedliche Transport-Backends.

Übertragbare Prinzipien:

- Transportkontext vom Read/Write-Modell trennen.
- Wenige Kernoperationen.
- Batch Reads/Writes als First-Class-Operation.
- Timeouts/Recovery konfigurierbar.
- Low-Level-Raw-Zugriff bleibt verfügbar.

Verbesserung gegenüber libmodbus für Fountain:

- Fountain-Datenpunkte haben Namen, Typen, Constraints und Access-Metadaten. Diese Informationen sollen in C++ compile-time nutzbar sein.
- Fountain besitzt Push-Events und Authentisierung; daher ist ein Cache/Event-Modell sinnvoll.

### 5.3 Eclipse Paho MQTT C++

Paho C++ liefert nützliche Muster für eine asynchrone Kommunikationsbibliothek:

- `async_client`;
- separate `connect_options`;
- separate `ssl_options`;
- Tokens zum Verfolgen asynchroner Operationen;
- Callback-Schnittstelle;
- automatische Reconnect-Optionen;
- Publish/Subscribe als klare Domänenoperationen.

Übertragbare Prinzipien:

- Security/Connect-Optionen sind eigene Konfigurationsobjekte.
- Asynchroner Core, aber einfache Synchronisationsmöglichkeiten.
- Reconnect gehört in die Library.
- Event/Callback-API ist ein gleichwertiger Teil der Library.

Nicht übernehmen:

- Fountain ist kein Broker-/Topic-System. Datenpunkte sollten nicht künstlich als MQTT-Topics modelliert werden.

### 5.4 Azure IoT C SDK

Das Azure IoT C SDK zeigt explizit zwei Ebenen:

- Low-Level API mit `DoWork()`/Process Loop;
- Convenience-Layer, der mehr Lifecycle-Arbeit übernimmt.

Das ist für Fountain besonders relevant.

Empfehlung:

```text
fountainer-core:
  deterministic, executor-/process-loop-fähig

fountainer-client:
  Convenience-Layer, eigener IO-Thread optional

fountainer-qt:
  QObject-/Signal-Adapter

fountainer-server:
  Backend-Acceptor und Device Registry
```

Damit können Embedded-/Server-Anwendungen die Eventloop-Kontrolle behalten, während Desktop-Anwendungen eine einfache API erhalten.

### 5.5 AWS IoT Device SDK

AWS IoT Device SDKs zeigen ebenfalls ein etabliertes Muster:

- TLS/X.509 als expliziter Teil der Verbindungsidentität;
- Device-/Connection-Objekt;
- asynchrones Publish/Subscribe;
- Connection Lifecycle Events;
- Reconnect-/Queue-Verhalten im SDK statt in jeder Anwendung.

Für Fountain ist besonders relevant, dass Security-Material als **Connection Configuration** behandelt wird und nicht in jeder Requestfunktion auftaucht.

### 5.6 Vergleichsmatrix

| Eigenschaft | libmodbus | open62541 | Paho C++ | Azure IoT | Empfohlen Fountain |
|---|---|---|---|---|---|
| Clientobjekt | ja | ja | ja | Handle | ja |
| Security Config getrennt | eingeschränkt | ja | ja | ja | ja |
| Sync Read/Write | ja | ja | indirekt | teilweise | ja |
| Async API | begrenzt | ja | ja | ja | ja |
| Batch Read/Write | ja | ja | topics separat | Featurespezifisch | ja, zentral |
| Typisierte Datenmodell-Metadaten | Register-basiert | Node/Variant | Payload frei | Payload frei | **stark typisierte Datapoints** |
| Subscription/Push | nein | ja | ja | Callbacks | ja |
| Cache im SDK | nein | begrenzt | nein | Featureabhängig | **ja, DatapointManager** |
| Polling Scheduler | Anwendung | Subscription bevorzugt | Broker Push | Process Loop | **ja, Fountain-spezifisch** |
| Transport austauschbar | ja | Plugins | Netzwerkstack | Transportprovider | **ja, ITextTransport** |
| Backend-Wiederverwendung | Server API separat | Client/Server | Broker-orientiert | Hub-orientiert | **Core gemeinsam, Client/Server Adapter** |

---

## 6. Designziele der neuen API

### 6.1 Primäre Ziele

1. **Ergonomisch:** normaler Nutzer braucht keine JSON-Envelopes.
2. **Typsicher:** falsche Datentypen sollen möglichst beim Kompilieren auffallen.
3. **Protokolltreu:** HMAC, Replay, Korrelation und Wire-Details bleiben unsichtbar.
4. **Backend-fähig:** Sessionlogik darf nicht an einen ausgehenden WSS-Dialer gebunden sein.
5. **Testbar:** Transport und Uhr müssen injizierbar sein.
6. **Asynchron intern:** mehrere Requests und Push-Events müssen möglich sein.
7. **Synchron bequem:** CLI/Testprogramme sollen einfache blockierende Methoden erhalten.
8. **Rate-limit-aware:** Polling und Log-Pull dürfen den ESP nicht überfahren.
9. **Observable:** Zustandswechsel und Fehler müssen strukturiert meldbar sein.
10. **Schema-getrieben:** Datenpunkte und Nachrichten werden generiert.

### 6.2 Nicht-Ziele

- keine generische IoT-Plattform;
- keine MQTT-Abstraktion;
- kein ORM-artiger „magischer“ Netzwerkzugriff über Property Getter;
- keine Qt-Abhängigkeit im Core;
- kein Verstecken gefährlicher Wartungsbefehle hinter harmlos klingenden Methoden.

---

## 7. Paket- und Modulstruktur

Empfehlung:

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

Für langfristige Backend-Nutzung ist eine physische Bibliothekstrennung sinnvoll:

```text
libfountainer-core
libfountainer-client
libfountainer-server
libfountainer-qt        optional
```

---

## 8. `Client` als High-Level-Fassade

### 8.1 Lebenszyklus

Zielablauf:

```text
Client erzeugen
-> Endpoint konfigurieren
-> TLS/mTLS konfigurieren
-> HMAC konfigurieren
-> connect()
-> ConnectionInfo prüfen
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

    RawProtocol& raw(); // Escape hatch, bewusst nicht Default-API
};
```

### 8.2 Warum `connect()` erst bei Fountain `RUNNING` erfolgreich ist

Ein Frameworkbenutzer erwartet:

```cpp
if (client.connect()) {
    client.datapoints().read(...);
}
```

Wenn `connect()` bereits nach WSS zurückkehrt, können unmittelbar folgende Control-Requests firmwareseitig ignoriert werden, weil `fp_session.c` `dp_write`, `command`, `log_*` erst im `running`-Zustand akzeptiert.

Deshalb:

```text
connect success = TCP + TLS + WS + hello + hello_ack + session proof + ota decision
```

### 8.3 Builder vs. Setter

Für maximale Einfachheit wird die Setter-Reihenfolge unterstützt:

```cpp
Client client{endpoint};
client.security().set_tls(...);
client.security().set_hmac(...);
auto r = client.connect();
```

Für serverseitige/immutable Konfiguration kann zusätzlich ein Builder angeboten werden:

```cpp
auto client = Client::builder(endpoint)
    .with_tls(...)
    .with_hmac(...)
    .with_reconnect(...)
    .build();
```

Nach `connect()` dürfen Security-Parameter nicht still geändert werden. Setter geben dann `InvalidState` zurück oder erfordern einen expliziten Reconnect.

---

## 9. Security API

### 9.1 TLS und HMAC sind getrennte Sicherheitsdomänen

TLS/mTLS:

- verschlüsselt den Transport;
- validiert Serverzertifikat/CA;
- authentisiert mit Client-Zertifikat.

Fountain HMAC:

- authentisiert Control-Nachrichten;
- bindet Device-ID, KID, Nonces und Sequenz an die Session;
- schützt vor Replay.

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

### 9.2 Kein stilles „unsicher“

Der aktuelle Code unterstützt `verify_peer=false` und einen `verify_hostname="auto"` Modus, der bei IP-Adressen keinen Hostname-Check macht.

Für eine Framework-API sollte die Sicherheitsabsicht explizit sein:

```cpp
enum class EndpointIdentityPolicy {
    VerifyDnsName,
    VerifyCertificateChainOnly, // bewusst für lokale IP + private CA
};
```

`VerifyCertificateChainOnly` ist für die lokale DHCP/IP-Situation legitim, darf aber nicht still aus einer Heuristik entstehen.

Unsichere Entwicklungseinstellungen gehören unter einen expliziten Namespace/Flag:

```cpp
UnsafeTlsOptions
```

und dürfen nicht Default sein.

### 9.3 Backend Credentials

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

Wichtig:

- mehrere Geräte;
- Key Rotation;
- mehrere KIDs;
- Vault/DB;
- kein Key in Logs;
- Keymaterial im Speicher nach Möglichkeit zeroizen.

---

## 10. Datenpunktkatalog: wichtigste API-Entscheidung

### 10.1 Kein String als Standard

Nicht:

```cpp
client.datapoints().read("Fon_Current_Pressure");
```

als primäre API.

Sondern:

```cpp
#include <fountainer/datapoints/generated.hpp>

auto value = client.datapoints().read(dp::Fon_Current_Pressure);
```

### 10.2 Generierung aus `dp_list.def`

`dp_list.def` enthält bereits:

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

Das C++-Framework soll daraus beim Release/Build automatisch `generated.hpp` erzeugen.

Kein zweiter manuell gepflegter Datenpunktkatalog.

### 10.3 Generierter C++-Typ

Beispiel:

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

Generiert:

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

### 10.4 Compile-Time Write-Sicherheit

Ein RO-Datenpunkt soll nicht versehentlich beschreibbar sein.

Mit C++20 Concepts:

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

Dann ist dies ein Compile-Fehler:

```cpp
client.datapoints().write(
    dp::Device_SW_Version,
    "fake"
);
```

### 10.5 Dynamische API zusätzlich erhalten

Tools/GUI/Backend brauchen manchmal Laufzeitnamen:

```cpp
auto r = client.datapoints().read("Fon_Current_Pressure");
```

Dafür:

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

Die dynamische API ist ein zweiter Layer, nicht die Default-API.

---

## 11. `DatapointManager`

### 11.1 Verantwortung

Der Manager besitzt:

1. Datenpunktkatalog-Zugriff;
2. Read/Write-Operationen;
3. Cache;
4. Readback-Verarbeitung;
5. Push-`dp_report` Verarbeitung;
6. Staging/Commit für Konfigurationseditoren;
7. Subscriptions.

Er besitzt **keine Timerlogik** für zyklisches Polling. Dafür ist `DatapointPoller` zuständig.

### 11.2 Direkte Operationen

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

### 11.3 Batch Write

```cpp
DatapointWriteSet changes;

changes
    .set(dp::Fon_Min_Pressure, 2.1f)
    .set(dp::Fon_Max_Pressure, 3.6f)
    .set(dp::Fon_Report_Interval, std::uint16_t{10});

auto result = dps.write(changes);
```

Das entspricht direkt der atomaren Semantik von `dp_write_batch()`.

### 11.4 Readback ausnutzen

`task_com_apply_dp_write()` erzeugt nach erfolgreichem Write automatisch `readback`.

Deshalb:

```text
write()
-> dp_write
-> dp_write_result.readback
-> Cache aktualisieren
```

Kein direkt anschließender `dp_read` nötig.

### 11.5 Cache API

Die Begriffe sollten Netzwerk und Cache klar unterscheiden.

Empfohlen:

```cpp
read(dp)      // Netzwerk
cached(dp)    // ausschließlich lokaler Cache
stage(dp, v)  // lokale gewünschte Änderung
commit()      // staged Werte atomar schreiben
discard()     // staging verwerfen
```

Nicht empfohlen ist eine API, bei der `get()` manchmal Netzwerkverkehr erzeugt.

Cachewert:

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

Quellen:

```cpp
enum class DatapointSource {
    ExplicitRead,
    PeriodicPoll,
    UnsolicitedReport,
    WriteReadback
};
```

Qualität:

```cpp
enum class DataQuality {
    Unknown,
    Good,
    Stale,
    Invalid
};
```

### 11.6 Staging/Commit für GUI

```cpp
dps.stage(dp::Fon_Min_Pressure, 2.1f);
dps.stage(dp::Fon_Max_Pressure, 3.6f);

if (dps.has_staged_changes()) {
    auto result = dps.commit();
}
```

Das ist für Konfigurationsdialoge sauberer als sofortiges Schreiben jedes UI-Edits.

### 11.7 Constraints

Einzelwert-Constraints werden clientseitig vorvalidiert:

- Typ;
- min/max;
- Stringlänge `< 64`.

Firmwarevalidierung bleibt trotzdem autoritativ.

Cross-Field-Constraints werden ebenfalls aus einem gemeinsamen Schema oder einem generierten Validator abgebildet, dürfen aber niemals die Firmwarevalidierung ersetzen.

Aktuell relevante Beispiele:

```text
AlertLow < MinPressure < MaxPressure < AlertHigh
MinOnTime < MaxOnTime
DryRunDetectTime < MaxOnTime
```

---

## 12. Vollständiges Lesen aller Datenpunkte

### 12.1 Firmwarebesonderheit

Das Protokoll beschreibt eine leere `names`-Liste als Full Snapshot.

Die lokale Integration macht bei leerer Liste aber:

```c
dp_report_full_noreset(dp_out);
```

und diese Funktion liefert nur `VOLATILE` Datenpunkte.

Damit werden lokal nur **53 von 104** Datenpunkten zurückgegeben.

### 12.2 Framework-Verhalten

`read_all()` darf deshalb nicht implementiert werden als:

```cpp
read({});
```

Sondern:

```text
DatapointCatalog::all()
-> alle 104 Wire-Namen
-> expliziter dp_read
```

Bei 104 aktuellen Namen ist die Requestgröße noch innerhalb des lokalen 4096-Byte-Frames.

### 12.3 Langfristige Firmwarekorrektur

Die sauberste Spezifikationskorrektur wäre, dass ein `dp_read` mit `names=[]` auch lokal tatsächlich alle Datenpunkte liefert, ohne dabei die Cloud-On-Change-Baseline zu verändern.

Bis dahin kapselt `read_all()` den Unterschied.

---

## 13. `DatapointPoller`

### 13.1 Eigene Klasse, kein Timer pro Datenpunkt

Nicht:

```text
104 Datenpunkte
-> 104 Timer
-> 104 unabhängige Requests
```

Sondern:

```text
ein Scheduler
-> fällige Datenpunkte sammeln
-> nach Deadline/Intervall gruppieren
-> einen oder wenige dp_read Requests erzeugen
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

Zusätzlich:

```cpp
poll.start_defaults();
```

Die generierten Descriptoren enthalten eine **Client-Empfehlung** zur Poll-Klasse. Diese Poll-Empfehlung ist keine Firmware-Semantik und sollte in einer separaten Client-Metadatendatei oder generierbaren Overlay-Konfiguration liegen, damit `dp_list.def` nicht mit Desktop-Policy vermischt wird.

Empfohlene Klassen:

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
OnConnect: einmal
Disabled: nie automatisch
```

Für Druckvisualisierung kann `Realtime` auf 250–500 ms heruntergesetzt werden.

### 13.4 Request-Coalescing

Wenn zum Zeitpunkt `t` fällig sind:

```text
Pressure 1 s
State    1 s
Relay    1 s
RSSI     5 s
```

wird **ein** Request erzeugt:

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

### 13.5 Rate-Limit-Budget

Der Poller sollte nicht die gesamte Firmwarekapazität von 5 Frames/s für sich beanspruchen.

Empfohlene interne Policy:

```cpp
PollBudget {
    .steady_state_requests_per_second = 4,
    .burst = 8
}
```

Damit bleibt Kapazität für:

- Benutzer-Write;
- Command;
- Log-Abruf;
- Keepalive;
- Retry.

### 13.6 Prioritätsqueue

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

Beispiel:

```text
set_state(Off)    SafetyControl
dp_write          InteractiveControl
user read()       InteractiveRead
poll read         Polling
```

Ein Pump-Off-Command darf nicht hinter einer Pollingqueue stehen.

### 13.7 Kein Aufstauen

Wenn ein Poll von 1 s noch läuft, wird nicht ein zweiter identischer Poll angehängt.

Intern:

```text
due + same datapoint already in-flight
-> coalesce/skip
```

Statistik:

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

Nächste Deadline wird aus dem geplanten Zeitraster berechnet, nicht aus „Antwortzeit + Intervall“.

Bei starker Verzögerung werden verpasste Zyklen **nicht nachgeholt**, sondern übersprungen.

### 13.9 Push + Poll Hybrid

Cloud-Fountain kann `heartbeat`, periodische `dp_report` und `fill_changes` nutzen.

Lokale Sessions haben dies derzeit deaktiviert.

Der Manager verarbeitet beide Fälle gleich:

```text
poll reply dp_report ----+
                         |
unsolicited dp_report ---+--> DatapointManager cache
```

Dadurch kann das Backend später Push-first arbeiten, während der lokale Client Poll-first arbeitet.

---

## 14. Subscription API

Subscriptions beziehen sich auf **Cache-/Datenpunktänderungen**, nicht zwingend auf ein einzelnes Wire-Protokollfeature.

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

Der Rückgabewert ist ein RAII-Token:

```cpp
Subscription token;
```

Beim Destruktor wird automatisch abgemeldet.

Globale Subscription:

```cpp
auto all = client.datapoints().subscribe_all(
    [](const AnyDatapointChange& c) {
        telemetry_sink(c);
    }
);
```

Callbacks dürfen niemals unter internen Manager-Mutexen ausgeführt werden.

---

## 15. Command API

Wire-Strings gehören nicht in Anwendungscode.

### 15.1 Normale Operationen

```cpp
client.commands().set_state(FountainState::Off);
client.commands().set_state(FountainState::Auto);
client.commands().restart_pump();
client.commands().turn_on_for(30s);
client.commands().reboot();
```

`turn_on_duration` arbeitet firmwareseitig in 30-Sekunden-Schritten. Die C++-API akzeptiert `std::chrono::seconds` und validiert/konvertiert.

### 15.2 Diagnosebefehle separieren

Im untersuchten Firmwarestand existieren außerdem:

```text
wd_fault
link_fault
```

`link_fault` wird in `task_com_apply_command()` abgefangen und liegt bewusst nicht im Device-Layer `command.c`.

Diese Operationen gehören nicht neben normale Pumpensteuerung:

```cpp
client.maintenance().diagnostics().inject_watchdog_fault(...);
client.maintenance().diagnostics().force_poor_link(...);
```

Optional können sie durch:

```cpp
ClientOptions::enable_test_commands
```

explizit freigeschaltet werden.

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

Remote `rejected` ist nicht dasselbe wie ein Transportfehler.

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

### 16.2 Automatische Pagination

`read_all()` paginiert intern.

Wichtig: `task_com_fill_log_batch()` kann wegen Bytebudget weniger Records serialisieren als ursprünglich aus dem Ring gelesen wurden, während `next_seq` den globalen Ringzustand beschreibt.

Darum wird für die nächste Seite nach einem gekürzten Batch die Sequenz des **letzten tatsächlich empfangenen Records** verwendet, nicht blind `next_seq`.

### 16.3 Framegröße

Firmware-Budget:

```text
normal: 24,000 Byte
poor link: 4,000 Byte
max_records: 128
```

Empfehlung für C++ WSS RX:

```text
64 KiB
```

### 16.4 Log-Command-Datenpunkt

`Log_Command` bleibt als Datenpunkt vollständig unterstützt, die bequemere API lautet aber:

```cpp
client.logs().clear_runtime();
client.logs().ack_previous(...);
client.logs().flush();
```

Gefährliche/destruktive Operationen werden so semantisch sichtbar.

---

## 17. OTA API

### 17.1 Handshake-OTA-Entscheidung

Der Device sendet nach `hello_ack` einen signierten `ota_check`.

Der Controller braucht eine Policy:

```cpp
class OtaPolicy {
public:
    virtual OtaDecision check(
        const DeviceInfo& device,
        const OtaCheck& check
    ) = 0;
};
```

Lokale App:

```cpp
NoUpdatePolicy
```

Backend:

```cpp
DatabaseOtaPolicy
```

### 17.2 Entscheidungstyp

```cpp
using OtaDecision = std::variant<
    NoUpdate,
    OtaAvailable
>;
```

### 17.3 Lokaler Modus

Da `local_protocol.c` `on_ota` bewusst `NULL` lässt, sollte der lokale `Client` standardmäßig immer `ota_none` antworten.

Ein vollständiger OTA-Workflow gehört in das Backend/Cloud-Profil, sofern die Firmwareseite dafür angebunden ist.

---

## 18. Event API

```cpp
client.events().on_connection_state(...);
client.events().on_heartbeat(...);
client.events().on_device_alert(...);
client.events().on_ota_status(...);
client.events().on_protocol_warning(...);
```

Alternativ typisiert:

```cpp
auto sub = client.events().subscribe<DeviceAlert>(
    [](const DeviceAlert& alert) { ... }
);
```

`dp_report` wird primär vom `DatapointManager` konsumiert, kann aber zusätzlich als Raw/Diagnostic Event angeboten werden.

Unbekannte zukünftige Message-Typen:

```cpp
client.raw().on_unknown_message(...)
```

statt Disconnect.

---

## 19. Result-/Fehlermodell

### 19.1 Kein Exception-only-Design

Netzwerkfehler sind erwartbare Laufzeitzustände und sollten als Werte behandelbar sein.

```cpp
template<typename T>
using Result = expected<T, Error>;
```

Bei C++20 kann dies eine eigene kleine `expected`-Implementierung sein; bei C++23 `std::expected`.

### 19.2 Fehlerdomains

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

### 19.3 Remote-Rejection getrennt behandeln

Transport erfolgreich, Device antwortet:

```json
{
  "status": "rejected",
  "errors": {
    "Foo": "out_of_range"
  }
}
```

ist **kein Verbindungsfehler**.

Deshalb:

```cpp
Result<WriteResult>
```

wobei:

```cpp
write_result.applied() == false
```

möglich ist.

### 19.4 Timeout

Nie:

```text
null JSON = timeout oder disconnect
```

Sondern:

```cpp
ErrorCode::RequestTimeout
ErrorCode::Disconnected
```

---

## 20. Request Dispatcher

Jeder Request benötigt eigene Metadaten:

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

Dispatcher-Aufgaben:

- `msg_id` generieren;
- erlaubte Antworttypen prüfen;
- `in_reply_to` korrelieren;
- Request-Timeout;
- Cancellation;
- Disconnect aller offenen Requests;
- Metriken;
- Queuepriorität;
- Rate-Limit-Budget.

Ein globaler Requesttimer wird entfernt.

---

## 21. Keepalive und Reconnect

### 21.1 Zwei Keepalive-Ebenen

1. WebSocket Ping/Pong zur Transporterkennung.
2. Fountain Text-Frame zur lokalen Firmware-Activity.

Empfehlung lokal:

```text
Fountain keepalive alle 240 s
```

z. B.:

```cpp
dp_read(["System_Uptime"])
```

Wenn ohnehin Polling aktiv ist, wird kein zusätzlicher Keepalive erzeugt.

### 21.2 Reconnect

Reconnect bleibt Bibliotheksverantwortung.

```cpp
ReconnectPolicy {
    .enabled = true,
    .initial_delay = 1s,
    .max_delay = 60s,
    .authentication_delay = 300s,
    .jitter = true
};
```

Nach Reconnect:

```text
Handshake
-> RUNNING
-> OnConnect Datenpunkte
-> optional read_all()/selected resync
-> Poller weiter
```

### 21.3 Cache während Disconnect

Werte werden nicht gelöscht, aber auf `Stale` gesetzt.

So kann eine GUI den letzten Wert anzeigen und gleichzeitig erkennen, dass er nicht aktuell ist.

---

## 22. Transportabstraktion und Backend-Wiederverwendung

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

Implementierungen:

```text
BeastWssDialerTransport
AcceptedBeastWssTransport
FakeTransport
```

Der Protokollkern kennt keine DNS-, TLS- oder Sockettypen.

### Backend

```text
Incoming WSS connection
-> AcceptedWssTransport
-> FountainControllerSession
-> CredentialProvider(device_id, kid)
-> DeviceSession
-> gleiche Datapoint-/Command-/Log-Domänenschicht
```

Eine `DeviceRegistry` kann später anbieten:

```cpp
auto device = registry.device(device_id);

device.datapoints().cached(dp::Fon_Current_Pressure);
device.commands().set_state(FountainState::Off);
```

So bleibt die Semantik zwischen lokaler Client-App und Backend nahezu identisch.

---

## 23. Threading-/Executor-Modell

### 23.1 Core

Alle Socket-/Session-Operationen werden auf einem seriellen Executor/Strand ausgeführt.

### 23.2 Convenience Client

Standardmäßig kann `Client` einen eigenen IO-Thread besitzen.

Damit funktionieren blockierende Convenience-Aufrufe:

```cpp
client.connect();
client.datapoints().read(...);
```

ohne dass der Benutzer selbst `io_context.run()` verwalten muss.

### 23.3 Advanced Mode

Backend:

```cpp
Client client{endpoint, external_executor};
```

oder Core direkt.

### 23.4 Callback Dispatch

Callbacks sollten optional auf einen Application Executor verschoben werden können.

Qt-Adapter:

```text
core callback
-> queued invoke
-> Qt main thread
-> signal
```

Keine Qt-Abhängigkeit im Core.

---

## 24. API für Qt

Optionales Adapterpaket:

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

Für stark typisierte C++-Anwendung bleibt jedoch die Core-API bevorzugt.

---

## 25. Testkonzept über die Public API

Der Integrationstest soll **dieselbe API verwenden wie die spätere Anwendung**.

Keine spezielle JSON-Sequenz als primärer Testpfad.

### 25.1 Safe Integration Test

1. mTLS/WSS verbinden.
2. `hello/hello_ack/ota_check/ota_none` validieren.
3. `read_all()` mit expliziten 104 Namen.
4. alle 45 RW-Baselinewerte sichern.
5. Pumpe in einen sicheren Zustand (`Off`) bringen.
6. nichtdestruktive RW-Gruppen atomar schreiben.
7. `dp_write_result.status`, `errors`, `warning`, `readback` prüfen.
8. Baseline restaurieren.
9. finalen Readback gegen Baseline vergleichen.
10. Logs lesen.
11. vorherige Logs lesen, aber nicht automatisch löschen/acknowledgen.
12. Negativtests.
13. Reconnect/Keepalive testen.

### 25.2 Negativtests

Mindestens:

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

### 25.3 Destructive/Hardware Test separat

Nur explizit aktiviert:

```text
Network_Save = 2  reboot
Network_Save = 3  restore backup
Network_Save = 4  trial reboot
Log_Command = 1   clear runtime log
Log_Command = 2   ack previous boot
command reboot
command wd_fault
command link_fault
Pump-On/Manual-Verhalten
OTA
```

### 25.4 Restore Guard

Empfohlen:

```cpp
DatapointRestoreGuard restore{
    client.datapoints(),
    writable_selection
};
```

Bei normalem Testende und Exceptions/Fehlerpfaden wird soweit möglich die Baseline restauriert.

---

## 26. Schreibbare Datenpunkte: Testmatrix

| Schreibbarer Datenpunkt | Typ | Persistenz | Min | Max | Teststrategie |
|---|---:|---|---:|---:|---|
| `Fon_Fault_Ack` | `U8` | VOLATILE | `0.0` | `1.0` | Safe: `0` schreiben; funktionales Fault-Ack nur im Labor. |
| `Fon_Event_Label` | `U8` | VOLATILE | `0.0` | `7.0` | Wert ändern und anschließend Baseline restaurieren. |
| `Fon_Pressure_Manual` | `BOOL` | VOLATILE | `NAN` | `NAN` | Nur bei sicher ausgeschalteter Pumpe verändern; im Safe-Test alternativ Same-Value-Write. |
| `Fon_Pressure_Value` | `F32` | VOLATILE | `0.0` | `100.0` | Nur bei sicher ausgeschalteter Pumpe verändern; im Safe-Test alternativ Same-Value-Write. |
| `Fon_Min_Pressure` | `F32` | NVS | `0.0` | `10.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Max_Pressure` | `F32` | NVS | `0.0` | `10.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Alert_High_Pressure` | `F32` | NVS | `0.0` | `12.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Alert_Low_Pressure` | `F32` | NVS | `0.0` | `10.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Min_On_Time` | `U16` | NVS | `0.0` | `3600.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Max_On_Time` | `U16` | NVS | `10.0` | `65535.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Dry_Run_Detect_Time` | `U16` | NVS | `1.0` | `3600.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Dry_Run_Min_Rise` | `U16` | NVS | `0.0` | `10000.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Check_Valve_Timeout` | `U16` | NVS | `1.0` | `3600.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Pressure_Drop_Rate` | `U16` | NVS | `0.0` | `65535.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Report_Interval` | `U16` | NVS | `1.0` | `3600.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Sensor_Offset` | `I16` | NVS | `-5000.0` | `5000.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Sensor_Scale` | `F32` | NVS | `NAN` | `NAN` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Sensor_Range_Bar` | `F32` | NVS | `0.1` | `100.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Min_Off_Time` | `U16` | NVS | `0.0` | `3600.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Filter_Alpha` | `F32` | NVS | `0.01` | `1.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Stable_Slope` | `F32` | NVS | `0.001` | `1.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Max_Starts_Per_Hour` | `U8` | NVS | `1.0` | `16.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Hand_Min_Pressure` | `F32` | NVS | `0.0` | `100.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Hand_Max_Pressure` | `F32` | NVS | `0.0` | `100.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Tank_Min_Pressure` | `F32` | NVS | `0.0` | `100.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Tank_Max_Pressure` | `F32` | NVS | `0.0` | `100.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Hand_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Tank_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Unknown_Max_Duration` | `U16` | NVS | `1.0` | `1440.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Flow_K_Hand` | `F32` | NVS | `0.0` | `1000.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Fon_Flow_K_Tank` | `F32` | NVS | `0.0` | `1000.0` | In atomarem Konfigurations-Batch auf gültigen Alternativwert setzen, Readback prüfen, danach Baseline atomar restaurieren. |
| `Network_SSID` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_Password` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_Server` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_Server_Port` | `U16` | NVS | `1.0` | `65535.0` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_DHCP` | `BOOL` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_IP_Address` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_Subnetmask` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Network_Gateway` | `STR` | NVS | `NAN` | `NAN` | Safe-Test: aktuellen Wert erneut schreiben; echte Mutation nur in isolierter Netzwerktestumgebung. |
| `Net_PS_Override` | `U8` | NVS | `0.0` | `2.0` | Alternativen Wert 0/1/2 schreiben und anschließend restaurieren. |
| `Log_Enabled` | `BOOL` | NVS | `NAN` | `NAN` | Alternativwert schreiben, Readback prüfen, Baseline restaurieren. |
| `Log_Runtime_Level` | `U8` | NVS | `0.0` | `5.0` | Alternativwert schreiben, Readback prüfen, Baseline restaurieren. |
| `Log_Flash_Level` | `U8` | NVS | `0.0` | `5.0` | Alternativwert schreiben, Readback prüfen, Baseline restaurieren. |
| `Network_Save` | `U8` | VOLATILE | `0.0` | `4.0` | `1` für sicheren Persist-Pfad; `2/3/4` ausschließlich Destructive-Test. |
| `Log_Command` | `U8` | VOLATILE | `0.0` | `3.0` | `3` (force flush; aktuell kompatibler No-op) im Safe-Test; `1/2` nur Destructive-Diagnostik. |

---

## 27. Polling- und Datenpunktkatalog

Die folgende Poll-Klasse ist eine **Client-Designempfehlung**, keine Firmwarevorgabe.

| Datenpunkt | Typ | Zugriff | Persistenz | Default | Min | Max | empfohlene Poll-Klasse |
|---|---:|---|---|---:|---:|---:|---|
| `Device_Serial_Number` | `U64` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — einmal nach erfolgreicher Fountain-Session |
| `Device_HW_Version` | `STR` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — einmal nach erfolgreicher Fountain-Session |
| `Device_SW_Version` | `STR` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — einmal nach erfolgreicher Fountain-Session |
| `Device_Build_Version` | `U64` | RO | STATIC | `0` | `NAN` | `NAN` | OnConnect — einmal nach erfolgreicher Fountain-Session |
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
| `Fon_Current_Pressure` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Sensor_Voltage_mV` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Current_State` | `ENUM` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Relay_Output` | `BOOL` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Run_Time` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Cycles_Total` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Remaining_Time` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Pressure_Filtered` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Pressure_Slope` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Demand_State` | `ENUM` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Anomaly_Score` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Event_Duration` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Est_Flow_L_Min` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Est_Volume_Total` | `F32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Fault_Code` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Starts_Per_Hour` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Sensor_Err_Count` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Sensor_Noise_mV` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Fon_Fault_Ack` | `U8` | RW | VOLATILE | `0` | `0.0` | `1.0` | Status — 5 s |
| `Fon_Event_Label` | `U8` | RW | VOLATILE | `0` | `0.0` | `7.0` | Status — 5 s |
| `Fon_Pressure_Manual` | `BOOL` | RW | VOLATILE | `0` | `NAN` | `NAN` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Pressure_Value` | `F32` | RW | VOLATILE | `0` | `0.0` | `100.0` | Realtime — 1 s Standard; bei Bedarf 250–500 ms |
| `Fon_Min_Pressure` | `F32` | RW | NVS | `2.0` | `0.0` | `10.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Max_Pressure` | `F32` | RW | NVS | `3.5` | `0.0` | `10.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Alert_High_Pressure` | `F32` | RW | NVS | `4.5` | `0.0` | `12.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Alert_Low_Pressure` | `F32` | RW | NVS | `0.3` | `0.0` | `10.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Min_On_Time` | `U16` | RW | NVS | `30` | `0.0` | `3600.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Max_On_Time` | `U16` | RW | NVS | `300` | `10.0` | `65535.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Dry_Run_Detect_Time` | `U16` | RW | NVS | `30` | `1.0` | `3600.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Dry_Run_Min_Rise` | `U16` | RW | NVS | `100` | `0.0` | `10000.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Check_Valve_Timeout` | `U16` | RW | NVS | `10` | `1.0` | `3600.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Pressure_Drop_Rate` | `U16` | RW | NVS | `500` | `0.0` | `65535.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Report_Interval` | `U16` | RW | NVS | `10` | `1.0` | `3600.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Sensor_Offset` | `I16` | RW | NVS | `0` | `-5000.0` | `5000.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Sensor_Scale` | `F32` | RW | NVS | `1.0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Sensor_Range_Bar` | `F32` | RW | NVS | `34.47` | `0.1` | `100.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Min_Off_Time` | `U16` | RW | NVS | `30` | `0.0` | `3600.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Filter_Alpha` | `F32` | RW | NVS | `0.1` | `0.01` | `1.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Stable_Slope` | `F32` | RW | NVS | `0.02` | `0.001` | `1.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Max_Starts_Per_Hour` | `U8` | RW | NVS | `10` | `1.0` | `16.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Hand_Min_Pressure` | `F32` | RW | NVS | `1.7` | `0.0` | `100.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Hand_Max_Pressure` | `F32` | RW | NVS | `2.0` | `0.0` | `100.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Tank_Min_Pressure` | `F32` | RW | NVS | `1.2` | `0.0` | `100.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Tank_Max_Pressure` | `F32` | RW | NVS | `1.6` | `0.0` | `100.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Hand_Max_Duration` | `U16` | RW | NVS | `20` | `1.0` | `1440.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Tank_Max_Duration` | `U16` | RW | NVS | `12` | `1.0` | `1440.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Unknown_Max_Duration` | `U16` | RW | NVS | `10` | `1.0` | `1440.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Flow_K_Hand` | `F32` | RW | NVS | `0` | `0.0` | `1000.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Fon_Flow_K_Tank` | `F32` | RW | NVS | `0` | `0.0` | `1000.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_SSID` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_Password` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Disabled — nur explizit lesen; sensibler Wert |
| `Network_Server` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_Server_Port` | `U16` | RW | NVS | `8443` | `1.0` | `65535.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_DHCP` | `BOOL` | RW | NVS | `1` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_IP_Address` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_Subnetmask` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_Gateway` | `STR` | RW | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Net_PS_Override` | `U8` | RW | NVS | `0` | `0.0` | `2.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_DHCP` | `BOOL` | RO | NVS | `1` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_IP_Address` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_Subnetmask` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_Gateway` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_Server` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_Server_Port` | `U16` | RO | NVS | `8443` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_SSID` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Backup_Password` | `STR` | RO | NVS | `0` | `NAN` | `NAN` | Disabled — nur explizit lesen; sensibler Wert |
| `Log_Enabled` | `BOOL` | RW | NVS | `1` | `NAN` | `NAN` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Log_Runtime_Level` | `U8` | RW | NVS | `3` | `0.0` | `5.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Log_Flash_Level` | `U8` | RW | NVS | `2` | `0.0` | `5.0` | Config — 60 s; nach Write sofort aus Readback aktualisieren |
| `Network_Save` | `U8` | RW | VOLATILE | `0` | `0.0` | `4.0` | Disabled — Command-Datenpunkt; nicht pollen |
| `Network_Trial_State` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Config — 60 s |
| `Log_Next_Seq` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Dropped` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Dropped_Flash` | `U32` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Prev_Boot_Available` | `BOOL` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `Log_Command` | `U8` | RW | VOLATILE | `0` | `0.0` | `3.0` | Disabled — Command-Datenpunkt; nicht pollen |
| `System_WD_Last_Channel` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_WD_Last_Checkpoint` | `U16` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |
| `System_WD_Reboot_Count` | `U8` | RO | VOLATILE | `0` | `NAN` | `NAN` | Status — 5 s |

---

## 28. Beispiel: vollständige Anwendung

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

    // GUI/Eventloop bzw. App-Lifetime ...

    client.disconnect();
}
```

---

## 29. Beispiel: Konfigurationseditor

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

## 30. Beispiel: Backend

Das Backend akzeptiert die TCP/TLS/WebSocket-Verbindung, verwendet ab Fountain aber denselben Controller-Core:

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

Danach:

```cpp
auto device = registry.device("esp32-a1b2...");

auto pressure =
    device.datapoints().cached(
        dp::Fon_Current_Pressure
    );
```

---

## 31. Versions- und Schema-Management

### 31.1 Datenpunkte

`generated.hpp` erhält Metadaten:

```cpp
inline constexpr std::string_view datapoint_schema_hash = "...";
inline constexpr std::size_t datapoint_count = 104;
```

### 31.2 Wire Messages

Auch `fountain_msgs` für C++ werden aus derselben Fountain-Protokollquelle generiert, nicht parallel von Hand gepflegt.

### 31.3 Optional zukünftiger Handshake

Langfristig wäre ein optionales Feld sinnvoll:

```json
{
  "dp_schema_hash": "...",
  "message_schema_version": "..."
}
```

Damit kann der Client beim Connect einen Katalog-Mismatch erkennen.

Bis dahin muss Unknown-Datapoint-Verhalten tolerant bleiben.

---

## 32. Observability

Library Logging sollte strukturiert und optional sein.

Events/Metriken:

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

Die Anwendung kann einen Logger injizieren:

```cpp
client.set_logger(logger);
```

Keine Secrets:

```text
kein HMAC Key
kein Private Key
kein Network_Password
keine vollständigen Auth-Envelopes auf INFO
```

---

## 33. API-Kompatibilität und Migration des aktuellen `src`

### Phase 1 — Core extrahieren

Aus vorhandenem Code übernehmen:

```text
auth.cpp
canonical.cpp
envelope.cpp
FountainSession State Machine
```

Neu:

```text
ITextTransport
RequestDispatcher
Result/Error
Message type validation
```

### Phase 2 — Beast-Transport

`WssClient` wird eine Implementierung von `ITextTransport`.

`ConnectionManager` wird in die `Client`-Lifecycle-Schicht integriert.

### Phase 3 — Generierter Datenpunktkatalog

Aus `dp_list.def`:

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
- Batch;
- Cache;
- Readback;
- Subscription.

### Phase 5 — Poller

- Defaultklassen;
- Coalescing;
- Rate-Budget;
- Keepalive;
- Reconnect-Resync.

### Phase 6 — Commands/Logs/Events

JSON-Sequenzen werden aus dem Core entfernt.

### Phase 7 — Backend Adapter

- accepted transport;
- CredentialProvider;
- DeviceRegistry;
- OtaPolicy.

### Phase 8 — Test Runner

Die bestehende `sequence` kann als separates CLI/Test-Tool erhalten bleiben:

```text
fountainer-test-runner
```

aber nicht als primäre Library-API.

---

## 34. Designentscheidungen, die bewusst nicht empfohlen werden

### 34.1 Datenpunktname als `enum class` ohne Typ

Nicht ausreichend:

```cpp
enum class Datapoint {
    Fon_Current_Pressure,
    Fon_Min_Pressure
};
```

Dabei geht der C++-Datentyp verloren.

### 34.2 `std::map<std::string, json>` als normale API

Das ist als Raw-Escape-Hatch okay, aber nicht als Frameworkoberfläche.

### 34.3 Polling im `DatapointManager`

Der Manager soll Zustand verwalten. Scheduling ist eine eigene Verantwortung.

### 34.4 104 Timer

Unnötig komplex, nicht rate-limit-freundlich.

### 34.5 `get()` mit verborgenem Netzwerkzugriff

Getter müssen vorhersehbar sein.

### 34.6 Automatischer Write bei Property-Zuweisung

Nicht:

```cpp
client.datapoints().Fon_Min_Pressure = 2.1f;
```

Netzwerkoperationen sollten sichtbar bleiben.

### 34.7 Exceptions für jede Device-Rejection

Remote-Rejections sind normale Protokollergebnisse und kein außergewöhnlicher Programmzustand.

### 34.8 Qt im Core

Verhindert saubere Backend-Wiederverwendung.

---

## 35. Empfohlene Public API — konsolidierte Übersicht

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

## 36. Priorisierte Entscheidungen

### Must-have vor einer ersten Framework-Version

1. `Client` als echte API statt `Application + config + sequence`.
2. `Result/Error` statt `null`-JSON.
3. Generierter Datenpunktkatalog.
4. Typisierte `read/write`.
5. `DatapointManager` + Cache.
6. `DatapointPoller`.
7. per-Request Deadline/Korrelation.
8. erwartete Antworttypen.
9. Fountain-Ready als Connect-Erfolg.
10. 64-KiB RX für Log-Batches.
11. Fountain-Level-Keepalive.
12. Control-Priorisierung gegenüber Polling.
13. `read_all()` mit expliziten Datenpunktnamen.
14. Command-/Log-Domänen-API.
15. Event API.

### Should-have

1. Staging/Commit.
2. typed subscriptions.
3. Backend `CredentialProvider`.
4. accepted transport.
5. Qt Adapter.
6. Schema Hash.
7. Metriken.
8. Request Cancellation.

### Later

1. Coroutines Adapter.
2. persistent local cache.
3. pluggable telemetry sink.
4. richer device registry.
5. OTA backend service.
6. schema negotiation.

---

## 37. Abschließende Bewertung

Das Fountain-Protokoll selbst eignet sich gut für eine Framework-API, weil es bereits mehrere Eigenschaften besitzt, die bei industriellen/IoT-Schnittstellen wertvoll sind:

- explizite Read-/Write-Operationen;
- atomare Writes;
- Readback;
- Datenpunkt-Metadaten;
- signierte Control-Nachrichten;
- Request-Korrelation;
- Push-Reports;
- Commands;
- Logs;
- OTA;
- Alerts.

Der größte Umbau ist deshalb **nicht das Wire-Protokoll**, sondern die C++-Abstraktion darüber.

Das empfohlene Modell kombiniert:

- die direkte Read/Write-Ergonomie von libmodbus;
- Session-/Subscription-Prinzipien von open62541;
- Connection-/Callback-/Reconnect-Muster von Paho;
- die Trennung von Low-Level-Process-Loop und Convenience-Layer aus Azure IoT;
- Security-/Connection-Configuration-Muster moderner IoT SDKs.

Der Kern der zukünftigen Entwicklererfahrung ist:

```text
Client
  -> Security
  -> connect
  -> DatapointManager
  -> Poller/Subscriptions
  -> Commands/Logs/Maintenance
```

und **nicht**:

```text
JSON Config
  -> Protocol Handler
  -> String Message Type
  -> JSON Body
  -> Callback
  -> Log Output
```

Wenn diese Grenze konsequent umgesetzt wird, kann dieselbe Fountain-Domänenschicht sowohl für eine lokale LXQt/Qt-Anwendung als auch für ein späteres Multi-Device-Backend verwendet werden.

---

## 38. Referenzen zu etablierten APIs

Die folgenden Primärdokumentationen wurden für den API-Vergleich herangezogen:

- open62541 Client API: https://open62541.org/doc/master/client.html
- open62541 Client Subscriptions: https://open62541.org/doc/v1.4.4/client_subscriptions.html
- open62541 Projekt/Features: https://open62541.org/doc/v1.5.0/
- libmodbus Reference: https://libmodbus.org/reference/
- libmodbus `modbus_read_registers`: https://libmodbus.org/reference/modbus_read_registers/
- libmodbus `modbus_write_registers`: https://libmodbus.org/reference/modbus_write_registers/
- libmodbus Error Recovery: https://libmodbus.org/reference/modbus_set_error_recovery/
- Eclipse Paho C++ `async_client`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1async__client.html
- Eclipse Paho C++ `connect_options`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1connect__options.html
- Eclipse Paho C++ `ssl_options`: https://eclipse.dev/paho/files/cppdoc/classmqtt_1_1ssl__options.html
- Azure IoT C SDK Low-Level Device Client: https://azure.github.io/azure-iot-sdk-c/iothub__device__client__ll_8h.html
- Azure IoT Middleware / Low-Level-vs-Convenience-Erklärung: https://azure.github.io/azure-iot-middleware-freertos/md_docs_azure_iot_c_sdk_port.html
- AWS IoT Device SDK Übersicht: https://docs.aws.amazon.com/iot/latest/developerguide/iot-sdks.html
- AWS IoT MQTT/Device SDK Kommunikation: https://docs.aws.amazon.com/iot/latest/developerguide/mqtt.html
