# Fountainer Client Framework – Basis

## 1. Ziel

Dieses Dokument beschreibt die Basisarchitektur für eine Linux-Applikation in C++, die sich mit der geplanten `firmware_server`-Erweiterung der `fountainer_firmware` verbindet.

Die Anwendung soll zunächst ausschließlich die Transport-, Sicherheits- und Verbindungsinfrastruktur bereitstellen.

Die konkreten Fountain-v2.2-Protokollfunktionen wie:

- `hello`
- `hello_ack`
- `ota_check`
- `dp_read`
- `dp_write`
- `command`
- HMAC-Nachrichtenaufbau
- Sequenzverwaltung
- Replay-Schutz
- Fountain-spezifische JSON-Auswertung

werden in dieser ersten Framework-Stufe noch nicht implementiert.

Das Ziel ist eine robuste, klar strukturierte Grundlage, auf der später die Fountain-Protokollschicht aufgebaut werden kann, ohne Netzwerk-, TLS- oder Threading-Code erneut umbauen zu müssen.

---

# 2. Zielplattform

Die Client-Applikation läuft unter Linux.

Empfohlene technische Basis:

```text
Programmiersprache: C++20
Build-System:       CMake
Netzwerk:           Boost.Asio
WebSocket:          Boost.Beast
TLS:                OpenSSL
Konfiguration:      JSON
Betriebssystem:     Linux
```

Die Anwendung soll sowohl interaktiv als Kommandozeilenprogramm als auch später als `systemd`-Service betrieben werden können.

---

# 3. Kommunikationsweg

Die Linux-Applikation verbindet sich mit dem lokalen Server der Fountainer-Firmware.

```text
Linux Client
     │
     ▼
TCP
     │
     ▼
TLS / mTLS
     │
     ▼
WebSocket Secure
     │
     ▼
WSS
     │
     ▼
ESP32-S3
firmware_server
```

Später kommt oberhalb der Transportebene hinzu:

```text
Linux Client
     │
     ▼
Fountain Protocol Layer
     │
     ▼
JSON Messages
     │
     ▼
WSS Transport
     │
     ▼
ESP32-S3
```

Die Transportklasse selbst darf das Fountain-Protokoll nicht kennen.

---

# 4. Architekturgrundsatz

Die Anwendung wird in mehrere klar getrennte Schichten aufgeteilt.

```text
                    Application
                        │
                        ▼
                ConnectionManager
                        │
                        ▼
                    WssClient
                        │
              ┌─────────┴─────────┐
              ▼                   ▼
          Boost.Beast         Boost.Asio
              │                   │
              └─────────┬─────────┘
                        ▼
                     OpenSSL
                        │
                        ▼
                    TLS / mTLS
                        │
                        ▼
                     ESP32-S3
```

Später:

```text
                    Application
                        │
                        ▼
              FountainProtocol
                        │
                        ▼
                ConnectionManager
                        │
                        ▼
                    WssClient
```

Wichtige Regel:

> `WssClient` kennt keine Fountain-Nachrichtentypen und keine Fountain-JSON-Strukturen.

---

# 5. Vorgeschlagene Projektstruktur

```text
fountainer_client/
│
├── CMakeLists.txt
├── README.md
│
├── config/
│   └── client.json
│
├── certs/
│   ├── root_ca.crt
│   ├── client.crt
│   └── README.md
│
├── include/
│   └── fountainer/
│       ├── application.hpp
│       ├── config.hpp
│       │
│       ├── network/
│       │   ├── wss_client.hpp
│       │   ├── connection_manager.hpp
│       │   └── connection_state.hpp
│       │
│       ├── security/
│       │   └── tls_context.hpp
│       │
│       ├── logging/
│       │   └── logger.hpp
│       │
│       └── protocol/
│           ├── protocol_handler.hpp
│           └── debug_protocol_handler.hpp
│
├── src/
│   ├── main.cpp
│   ├── application.cpp
│   ├── config.cpp
│   │
│   ├── network/
│   │   ├── wss_client.cpp
│   │   └── connection_manager.cpp
│   │
│   ├── security/
│   │   └── tls_context.cpp
│   │
│   ├── logging/
│   │   └── logger.cpp
│   │
│   └── protocol/
│       └── debug_protocol_handler.cpp
│
└── test/
    ├── CMakeLists.txt
    ├── test_config.cpp
    ├── test_connection_state.cpp
    └── test_reconnect.cpp
```

Private Keys sollten nicht im Repository liegen.

---

# 6. Hauptkomponenten

Die Basis besteht aus folgenden Komponenten:

```text
Application
Config
TlsContext
ConnectionManager
WssClient
IProtocolHandler
DebugProtocolHandler
Logger
```

---

# 7. `Application`

`Application` steuert den Lebenszyklus der gesamten Anwendung.

Aufgaben:

```text
Konfiguration laden
Logging initialisieren
TLS Context initialisieren
ConnectionManager erzeugen
Signalhandling registrieren
Event Loop starten
kontrolliertes Shutdown durchführen
```

Beispiel:

```cpp
class Application
{
public:
    explicit Application(const std::string& config_file);

    int run();

    void stop();

private:
    Config config_;
};
```

Der konkrete Besitz von Netzwerk- und TLS-Komponenten kann über `std::unique_ptr`, direkte Member oder Dependency Injection umgesetzt werden.

---

# 8. `main.cpp`

`main.cpp` soll bewusst sehr klein bleiben.

Beispiel:

```cpp
#include <iostream>
#include <fountainer/application.hpp>

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr
            << "Usage: fountainer_client <config.json>\n";

        return 1;
    }

    try
    {
        fountainer::Application app(argv[1]);

        return app.run();
    }
    catch (const std::exception& e)
    {
        std::cerr
            << "Fatal error: "
            << e.what()
            << '\n';

        return 1;
    }
}
```

---

# 9. Konfiguration

Die Verbindung soll nicht fest im Quellcode konfiguriert werden.

Empfohlen ist eine JSON-Datei.

Beispiel:

```json
{
  "device": {
    "host": "192.168.1.120",
    "port": 8443,
    "path": "/ws"
  },

  "tls": {
    "ca_file": "/etc/fountainer/certs/root_ca.crt",
    "client_cert_file": "/etc/fountainer/certs/client.crt",
    "client_key_file": "/etc/fountainer/private/client.key",
    "verify_peer": true,
    "use_mtls": true
  },

  "connection": {
    "auto_reconnect": true,
    "connect_timeout_s": 10,
    "reconnect_initial_s": 1,
    "reconnect_max_s": 30
  },

  "logging": {
    "level": "info"
  }
}
```

---

# 10. `Config`

Mögliche Datenstruktur:

```cpp
struct TlsConfig
{
    std::string ca_file;

    std::string client_cert_file;
    std::string client_key_file;

    bool verify_peer = true;
    bool use_mtls = true;
};

struct ConnectionConfig
{
    bool auto_reconnect = true;

    std::chrono::seconds connect_timeout{10};

    std::chrono::seconds reconnect_initial{1};
    std::chrono::seconds reconnect_max{30};
};

struct DeviceConfig
{
    std::string host;

    uint16_t port = 8443;

    std::string path = "/ws";
};

struct Config
{
    DeviceConfig device;
    TlsConfig tls;
    ConnectionConfig connection;
};
```

---

# 11. Konfigurationsvalidierung

Beim Start muss die Konfiguration geprüft werden.

Mindestens:

```text
host vorhanden
Port != 0
WebSocket-Pfad vorhanden
CA-Datei vorhanden
Client-Zertifikat vorhanden, falls mTLS aktiv
Client-Key vorhanden, falls mTLS aktiv
Timeouts > 0
Reconnect-Maximum >= Reconnect-Start
```

Fehler sollen bereits beim Start erkannt werden.

Nicht erst beim ersten Verbindungsversuch.

---

# 12. Zertifikatsarchitektur

Die `fountainer_firmware` verwendet bereits eine eigene Zertifikatsstruktur mit Root-CA und gerätebezogenen Zertifikaten.

Für den lokalen WSS-Server wird die Sicherheitsarchitektur erweitert.

Empfohlen:

```text
                          Root CA
                             │
              ┌──────────────┴──────────────┐
              │                             │
              ▼                             ▼
       ESP32 Server Cert             Linux Client Cert
           serverAuth                    clientAuth
              │                             │
              └──────────────┬──────────────┘
                             ▼
                            mTLS
```

Der ESP32 authentifiziert sich gegenüber der Linux-Anwendung.

Die Linux-Anwendung authentifiziert sich gegenüber dem ESP32.

---

# 13. Muss der Linux-Client ein Zertifikat besitzen?

Wenn der lokale Server **mutual TLS** verwendet:

```text
Ja.
```

Der Linux-Client benötigt dann:

```text
Root CA Certificate
Client Certificate
Client Private Key
```

Beispiel:

```text
root_ca.crt
client.crt
client.key
```

---

# 14. Aufgaben der drei Zertifikatsdateien

## `root_ca.crt`

Wird vom Linux-Client verwendet, um das Server-Zertifikat des ESP32 zu validieren.

```text
ESP32 sendet Server-Zertifikat
        │
        ▼
Linux prüft Signatur
        │
        ▼
Root CA vertrauenswürdig?
        │
        ├── nein → TLS-Verbindung abbrechen
        │
        └── ja → weiter
```

---

## `client.crt`

Ist die öffentliche Identität der Linux-Anwendung.

Der ESP32 prüft:

```text
Ist dieses Client-Zertifikat von einer vertrauenswürdigen CA ausgestellt?
```

---

## `client.key`

Ist der private Schlüssel des Linux-Clients.

Dieser muss geheim bleiben.

Er darf:

```text
nicht in Git
nicht in Logs
nicht in Crash-Ausgaben
nicht in JSON-Konfiguration im Klartext
```

gespeichert werden.

Die Konfiguration enthält nur den Dateipfad.

---

# 15. Eigene Identität pro Client

Nicht empfohlen:

```text
alle Linux-Clients verwenden dasselbe Zertifikat
```

Empfohlen:

```text
production-station-01
service-laptop-01
admin-workstation-01
service-tool-02
```

jeweils mit eigener Zertifikatsidentität.

Beispiel:

```text
CA/
├── root_ca.crt
│
├── device/
│   ├── FNT-000001/
│   ├── FNT-000002/
│   └── ...
│
└── clients/
    ├── production-station-01.crt
    ├── production-station-01.key
    │
    ├── service-laptop-01.crt
    ├── service-laptop-01.key
    │
    ├── admin-workstation-01.crt
    └── admin-workstation-01.key
```

Damit können später einzelne Clients:

```text
gesperrt
erneuert
ersetzt
autorisiert
identifiziert
```

werden.

---

# 16. Zertifikate nicht in die C++-Binary einbetten

Für Linux wird empfohlen:

```text
Zertifikate und Keys als externe Dateien laden.
```

Nicht empfohlen:

```cpp
static const char client_cert[] = "...";
static const char client_key[] = "...";
```

Vorteile externer Dateien:

```text
Zertifikatsrotation ohne Neukompilierung
Client-Key kann separat geschützt werden
leichter austauschbar
saubere Deployment-Struktur
keine Secrets im Binary
```

---

# 17. Empfohlene Linux-Dateistruktur

Systemweite Installation:

```text
/etc/fountainer/
├── client.json
│
└── certs/
    ├── root_ca.crt
    └── client.crt

/etc/fountainer/private/
└── client.key
```

Private Key:

```text
/etc/fountainer/private/client.key
```

soll nur für den Service-Benutzer lesbar sein.

Beispielsweise:

```text
Owner: fountainer
Mode:  0600
```

---

# 18. Client-Zertifikatsrolle

Das Linux-Zertifikat sollte als Client-Zertifikat ausgestellt werden.

Typischer Zweck:

```text
Extended Key Usage:
clientAuth
```

Das ESP32-Serverzertifikat dagegen:

```text
Extended Key Usage:
serverAuth
```

---

# 19. ESP32-Zertifikatsrolle

Für den neuen lokalen Server sollte der ESP32 idealerweise ein eigenes Serverzertifikat besitzen.

Beispiel:

```text
FNT-000123/
├── cloud_client.crt
├── cloud_client.key
│
├── local_server.crt
└── local_server.key
```

Bedeutung:

```text
cloud_client.crt / key

ESP32
  │
  ▼
fountainer_server
```

und:

```text
local_server.crt / key

Linux Client
  │
  ▼
ESP32
```

---

# 20. Alternative: kombiniertes Device-Zertifikat

Technisch kann ein Zertifikat bewusst für beide Rollen ausgestellt werden:

```text
Extended Key Usage:

clientAuth
serverAuth
```

Dann könnte derselbe Key/Cert-Satz für:

```text
ESP32 als Cloud Client

und

ESP32 als Local Server
```

verwendet werden.

Für eine Produktionsarchitektur wird jedoch eine klare Trennung der Rollen bevorzugt.

---

# 21. Variante ohne mTLS

Eine einfachere Variante wäre:

```text
Linux Client
     │
     ▼
TLS
     │
     ▼
ESP32 Server
```

Dabei besitzt nur der ESP32:

```text
Server-Zertifikat
Server-Key
```

Der Linux-Client besitzt nur:

```text
root_ca.crt
```

Dann kann Linux den ESP32 authentifizieren.

Der ESP32 kennt die Identität des Linux-Clients jedoch nicht über TLS.

Die Client-Authentifizierung müsste dann vollständig auf der späteren Fountain-Protokollebene erfolgen.

---

# 22. Empfehlung: mTLS

Für Produktions-, Service- und Administrationszugriffe wird empfohlen:

```text
mTLS
+
Fountain-Protokollauthentifizierung
```

Sicherheitsmodell:

```text
Linux Client
      │
      │ Client Certificate
      ▼
ESP32
      │
      │ Server Certificate
      ▼

gegenseitige TLS-Authentifizierung

            +

später:

Fountain v2.2
HMAC
Nonce
Sequence
Replay Protection
Authorization
```

Damit existieren zwei voneinander unabhängige Sicherheitsstufen.

---

# 23. `TlsContext`

TLS-Konfiguration wird in eine eigene Klasse ausgelagert.

Beispiel:

```cpp
class TlsContext
{
public:
    explicit TlsContext(const TlsConfig& config);

    boost::asio::ssl::context& context();

private:
    boost::asio::ssl::context context_;
};
```

Aufgaben:

```text
TLS Context erzeugen

Root CA laden

Peer Verification aktivieren

Client-Zertifikat laden

Client-Key laden

Private Key gegen Zertifikat prüfen

TLS Optionen setzen
```

---

# 24. OpenSSL / Boost.Asio TLS

Sinngemäß:

```cpp
context_.set_verify_mode(
    boost::asio::ssl::verify_peer);

context_.load_verify_file(
    config.ca_file);
```

Bei mTLS zusätzlich:

```cpp
context_.use_certificate_chain_file(
    config.client_cert_file);

context_.use_private_key_file(
    config.client_key_file,
    boost::asio::ssl::context::pem);
```

Zusätzlich sollte geprüft werden, dass Zertifikat und Private Key zusammenpassen.

---

# 25. Server-Zertifikat validieren

`verify_peer` reicht alleine nicht als vollständiges Sicherheitskonzept.

Zusätzlich muss geprüft werden, ob das Serverzertifikat zur erwarteten Identität gehört.

Bei DNS-Namen:

```text
Subject Alternative Name
```

soll gegen den erwarteten Hostnamen geprüft werden.

Bei direkten IP-Verbindungen muss die Zertifikatsstrategie entsprechend definiert werden.

Das ist insbesondere beim ESP32 relevant, da dieser häufig über eine lokale IP angesprochen wird.

---

# 26. Zertifikatsname und IP-Adressen

Wenn der Linux-Client verbindet zu:

```text
192.168.1.120
```

muss das Serverzertifikat entweder:

```text
eine passende IP-SAN
```

enthalten oder die Anwendung muss eine andere stabile Geräteidentität verwenden.

Beispielsweise:

```text
fnt-000123.local
```

oder einen festen lokalen DNS-/mDNS-Namen.

Das sollte bei der endgültigen PKI-Planung berücksichtigt werden.

---

# 27. `WssClient`

Der `WssClient` kapselt den gesamten Netzwerktransport.

Beispiel:

```cpp
class WssClient
{
public:
    using MessageHandler =
        std::function<void(std::string_view)>;

    using ConnectedHandler =
        std::function<void()>;

    using DisconnectedHandler =
        std::function<void()>;

    using ErrorHandler =
        std::function<void(const std::string&)>;

    WssClient(
        boost::asio::io_context& io,
        boost::asio::ssl::context& ssl);

    void connect(
        std::string host,
        uint16_t port,
        std::string path);

    void disconnect();

    void send(std::string message);

    void set_message_handler(MessageHandler handler);

    void set_connected_handler(
        ConnectedHandler handler);

    void set_disconnected_handler(
        DisconnectedHandler handler);

    void set_error_handler(
        ErrorHandler handler);
};
```

---

# 28. Interner Aufbau des `WssClient`

Intern enthält die Klasse ungefähr:

```text
Resolver
TCP Connection
TLS Stream
WebSocket Stream

Read Buffer

TX Queue

Timeout Timer

Connection State
```

Konzeptionell:

```cpp
tcp::resolver resolver_;

websocket::stream<
    boost::beast::ssl_stream<
        boost::beast::tcp_stream
    >
> ws_;

boost::beast::flat_buffer rx_buffer_;

std::deque<std::string> tx_queue_;
```

---

# 29. Asynchrones Netzwerkmodell

Die Anwendung soll von Beginn an asynchron arbeiten.

Nicht:

```text
resolve()
warte

connect()
warte

TLS handshake()
warte

WebSocket handshake()
warte

read()
warte
```

sondern:

```text
async_resolve
      │
      ▼
async_connect
      │
      ▼
async_tls_handshake
      │
      ▼
async_websocket_handshake
      │
      ▼
CONNECTED
      │
      ├── async_read
      │
      └── async_write
```

---

# 30. `io_context`

Zentrale Event Loop:

```cpp
boost::asio::io_context io_context;
```

Start:

```cpp
io_context.run();
```

Darüber laufen:

```text
DNS
TCP
TLS
WebSocket
Timer
Reconnect
Signals
```

---

# 31. Connection State Machine

Die Verbindung erhält einen expliziten Zustand.

```cpp
enum class ConnectionState
{
    Disconnected,

    Resolving,

    Connecting,

    TlsHandshake,

    WebSocketHandshake,

    Connected,

    Closing,

    ReconnectWait
};
```

---

# 32. State Machine

```text
DISCONNECTED
      │
      ▼
  RESOLVING
      │
      ▼
  CONNECTING
      │
      ▼
TLS_HANDSHAKE
      │
      ▼
WS_HANDSHAKE
      │
      ▼
  CONNECTED
      │
      │
      │ Fehler / Close
      ▼
   CLOSING
      │
      ▼
RECONNECT_WAIT
      │
      └──────────────► RESOLVING
```

---

# 33. `ConnectionManager`

Der `WssClient` übernimmt Transport.

Der `ConnectionManager` entscheidet:

```text
wann verbinden
wann reconnecten
wann abbrechen
wie Backoff funktioniert
wann endgültig stoppen
```

Beispiel:

```cpp
class ConnectionManager
{
public:
    void start();

    void stop();

    ConnectionState state() const;

private:
    void begin_connect();

    void schedule_reconnect();

    void handle_connected();

    void handle_disconnected();

    void handle_error(const std::string& error);

    ConnectionState state_;
};
```

---

# 34. Reconnect

Bei Verbindungsfehlern soll automatisch erneut verbunden werden.

Beispiel:

```text
1 Sekunde
2 Sekunden
5 Sekunden
10 Sekunden
30 Sekunden
30 Sekunden
...
```

Optional später:

```text
Exponential Backoff + Jitter
```

Das verhindert dauerhaft schnelles Reconnect-Spamming.

---

# 35. Fehlerfälle für Reconnect

Reconnect soll unter anderem funktionieren bei:

```text
ESP32 ausgeschaltet
ESP32 rebootet
WLAN-Verbindung unterbrochen
TLS-Verbindung abgebrochen
WebSocket geschlossen
Connection Reset
Timeout
temporärer Netzwerkfehler
```

Nicht jeder Fehler darf automatisch reconnecten.

Beispiele:

```text
falsche CA
ungültiges Client-Zertifikat
ungültiger Private Key
Konfigurationsfehler
```

sind eher permanente Fehler und sollten nicht in einer schnellen Endlosschleife reconnectet werden.

---

# 36. Fehlerklassifizierung

Empfohlen:

```cpp
enum class ConnectionErrorClass
{
    Temporary,
    Authentication,
    Configuration,
    Protocol,
    Fatal
};
```

Damit kann der Connection Manager entscheiden:

```text
Temporary
   → reconnect

Authentication
   → stoppen oder lange warten

Configuration
   → stoppen

Fatal
   → stoppen
```

---

# 37. TX-Serialisierung

WebSocket-Writes dürfen nicht parallel gestartet werden.

Nicht:

```text
Thread A → async_write
Thread B → async_write
Thread C → async_write
```

Stattdessen:

```text
send()
  │
  ▼
TX Queue
  │
  ▼
ein aktiver async_write
  │
  ▼
Write Callback
  │
  ▼
nächste Nachricht
```

---

# 38. TX Queue

Beispiel:

```cpp
std::deque<std::string> tx_queue_;

bool write_active_ = false;
```

`send()`:

```text
Nachricht einfügen

wenn kein Write aktiv:
    begin_write()
```

Nach Write-Abschluss:

```text
Eintrag entfernen

wenn Queue nicht leer:
    nächsten Write starten
```

---

# 39. Begrenzte TX Queue

Auch die Linux-Seite sollte keine unbegrenzte Queue besitzen.

Beispiel:

```cpp
static constexpr std::size_t MAX_TX_QUEUE = 100;
```

Wenn die Queue voll ist:

```text
Nachricht ablehnen
Fehler melden
oder Verbindung kontrolliert schließen
```

Die genaue Policy hängt später vom Fountain-Protokoll ab.

---

# 40. RX-Verarbeitung

In der Framework-Basis:

```text
WebSocket Text Frame
      │
      ▼
WssClient
      │
      ▼
on_message()
      │
      ▼
DebugProtocolHandler
```

Der Debug-Handler kann Nachrichten zunächst nur loggen.

---

# 41. Maximale RX-Größe

Auch der Linux-Client sollte eine maximale Framegröße konfigurieren.

Beispiel:

```text
64 KiB
```

oder deutlich kleiner, wenn das Fountain-Protokoll dies erlaubt.

Damit wird verhindert, dass ein defekter oder kompromittierter Server beliebig große Frames in den Client schiebt.

Die endgültige Größe sollte später an die Fountain-Protokollspezifikation angepasst werden.

---

# 42. Protokoll-Schnittstelle vorbereiten

Schon in der Basis wird eine Protokollschnittstelle definiert.

```cpp
class IProtocolHandler
{
public:
    virtual ~IProtocolHandler() = default;

    virtual void on_connected() = 0;

    virtual void on_disconnected() = 0;

    virtual void on_message(
        std::string_view message) = 0;
};
```

---

# 43. Debug Protocol Handler

Für die Framework-Phase:

```cpp
class DebugProtocolHandler final
    : public IProtocolHandler
{
public:
    void on_connected() override;

    void on_disconnected() override;

    void on_message(
        std::string_view message) override;
};
```

Dieser macht beispielsweise:

```text
Connected loggen

Disconnected loggen

eingehende Textframes ausgeben
```

---

# 44. Spätere Fountain-Schicht

Später wird nur:

```text
DebugProtocolHandler
```

gegen:

```text
FountainProtocolHandler
```

ausgetauscht.

Beispiel:

```cpp
class FountainProtocolHandler final
    : public IProtocolHandler
{
public:
    void on_connected() override;

    void on_disconnected() override;

    void on_message(
        std::string_view message) override;

private:
    // später:
    // Session State
    // JSON Parser
    // HMAC
    // Nonces
    // Sequence Counter
};
```

---

# 45. Thread-Modell – erste Version

Die erste Version soll bewusst einfach bleiben.

Empfohlen:

```text
Main Thread
     │
     ▼
io_context.run()
```

Damit laufen:

```text
DNS
TCP
TLS
WebSocket
Reconnect Timer
Signalhandling
```

in einem Event-Loop.

Solange die Protokollverarbeitung leichtgewichtig ist, ist kein zweiter Thread nötig.

---

# 46. Spätere Thread-Trennung

Wenn später:

```text
größere JSON-Verarbeitung
Datenbank
GUI
Dateioperationen
komplexe Protokollverarbeitung
```

hinzukommen, kann getrennt werden.

```text
Network Thread
      │
      ▼
RX Queue
      │
      ▼
Protocol/Application Thread
      │
      ▼
TX Queue
      │
      ▼
Network Thread
```

Wichtige Regel:

> Das Beast-WebSocket-Objekt bleibt im Besitz der Netzwerkseite.

Die Protokollschicht greift nicht direkt auf Socket oder TLS-Stream zu.

---

# 47. Strand bei mehreren Threads

Falls später mehrere Threads denselben `io_context` bedienen, sollte Boost.Asio `strand` verwendet werden, um Zugriffe auf die Connection zu serialisieren.

In der ersten Single-Thread-Version ist dies noch nicht zwingend notwendig.

Die Architektur sollte es aber ermöglichen.

---

# 48. Timeouts

Mindestens folgende Timeouts vorsehen:

```text
DNS Resolve Timeout
TCP Connect Timeout
TLS Handshake Timeout
WebSocket Handshake Timeout
Close Timeout
Reconnect Timer
```

Später:

```text
Fountain Handshake Timeout
Heartbeat Timeout
Request Timeout
```

---

# 49. WebSocket Subprotocol

Die bestehende Fountainer-Kommunikation verwendet das WebSocket-Subprotocol:

```text
fountain
```

Die Basisarchitektur soll eine Konfigurationsmöglichkeit dafür vorsehen.

Beispiel:

```cpp
std::string websocket_subprotocol = "fountain";
```

Die protokollspezifische Auswertung bleibt jedoch zunächst unimplementiert.

---

# 50. WebSocket Text Frames

Die Anwendung erwartet später Fountain-JSON als Textframes.

Der `WssClient` soll daher zwischen:

```text
Text Frames
Binary Frames
```

unterscheiden können.

Für die erste Fountainer-Version:

```text
Text Frames akzeptieren
Binary Frames ablehnen oder ignorieren
```

---

# 51. Logging

Von Anfang an sollten klare Kategorien verwendet werden.

Beispiel:

```text
APP
CONFIG
TLS
NETWORK
WEBSOCKET
CONNECTION
PROTOCOL
```

Beispielausgabe:

```text
[INFO]  APP starting fountainer_client

[INFO]  CONFIG loaded /etc/fountainer/client.json

[INFO]  CONNECTION connecting to 192.168.1.120:8443

[INFO]  TLS server certificate verified

[INFO]  TLS client certificate loaded

[INFO]  WEBSOCKET handshake completed

[INFO]  CONNECTION connected

[WARN]  CONNECTION peer closed connection

[INFO]  CONNECTION reconnect in 5 seconds
```

---

# 52. Keine Secrets loggen

Niemals loggen:

```text
Private Key
Private-Key-Inhalt
komplette Zertifikatsinhalte
Passphrases
spätere HMAC Keys
spätere Authentication Tokens
```

Zulässig:

```text
Certificate Subject
Issuer
Serial Number
Fingerprint
Expiry Date
```

sofern dies für Diagnosezwecke benötigt wird.

---

# 53. Signalhandling

Die Anwendung soll auf Linux sauber auf:

```text
SIGINT
SIGTERM
```

reagieren.

```text
SIGINT / SIGTERM
       │
       ▼
Application::stop()
       │
       ├── Auto-Reconnect deaktivieren
       ├── Timer abbrechen
       ├── WebSocket Close starten
       ├── Verbindung schließen
       └── io_context beenden
```

Damit funktioniert dieselbe Anwendung später als `systemd`-Service.

---

# 54. Sauberes Shutdown

Shutdown-Reihenfolge:

```text
Stop requested
      │
      ▼
Reconnect deaktivieren
      │
      ▼
neue TX-Nachrichten ablehnen
      │
      ▼
WebSocket Close
      │
      ▼
TLS/TCP schließen
      │
      ▼
Timer abbrechen
      │
      ▼
io_context stoppen
```

---

# 55. CMake-Basis

Beispiel:

```cmake
cmake_minimum_required(VERSION 3.20)

project(
    fountainer_client
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Boost REQUIRED COMPONENTS system)
find_package(OpenSSL REQUIRED)

add_executable(
    fountainer_client

    src/main.cpp
    src/application.cpp
    src/config.cpp

    src/network/wss_client.cpp
    src/network/connection_manager.cpp

    src/security/tls_context.cpp

    src/logging/logger.cpp

    src/protocol/debug_protocol_handler.cpp
)

target_include_directories(
    fountainer_client
    PRIVATE
        include
)

target_link_libraries(
    fountainer_client
    PRIVATE
        Boost::system
        OpenSSL::SSL
        OpenSSL::Crypto
)
```

Für JSON kann später beispielsweise eine separate Bibliothek eingebunden werden.

Diese Entscheidung ist für die Transportbasis noch nicht kritisch.

---

# 56. Compiler-Warnings

Für das Projekt sollten strenge Compiler-Warnings aktiviert werden.

Beispiel GCC/Clang:

```cmake
target_compile_options(
    fountainer_client
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
)
```

Warnings sollten möglichst als Fehler behandelt werden, sobald die Codebasis stabil ist.

---

# 57. Sanitizer für Entwicklung

In Debug-Builds empfohlen:

```text
AddressSanitizer
UndefinedBehaviorSanitizer
```

Optional:

```text
ThreadSanitizer
```

wenn später mehrere Threads verwendet werden.

---

# 58. Build-Varianten

Empfohlen:

```text
Debug
Release
RelWithDebInfo
```

Später optional:

```text
Production
```

mit restriktiveren Logging-Einstellungen.

---

# 59. Teststrategie

Die Transportbasis kann unabhängig vom Fountain-Protokoll getestet werden.

Tests sollten in mehreren Ebenen aufgebaut werden.

---

# 60. Konfigurationstests

Testfälle:

```text
gültige Konfiguration

fehlender Host

ungültiger Port

fehlende CA-Datei

fehlendes Client-Zertifikat bei mTLS

fehlender Client-Key

ungültige Timeout-Werte
```

---

# 61. TLS-Tests

Testfälle:

```text
gültige CA

falsche CA

ungültiges Serverzertifikat

abgelaufenes Serverzertifikat

gültiges Client-Zertifikat

falsches Client-Zertifikat

Client-Zertifikat unbekannter CA

Client-Key passt nicht zum Zertifikat
```

---

# 62. WebSocket-Tests

```text
korrekter WSS Endpoint

falscher Port

falscher Pfad

Server antwortet ohne WebSocket Upgrade

WebSocket Close

Server rebootet während Session
```

---

# 63. Reconnect-Tests

```text
ESP32 zunächst offline

Client startet

ESP32 wird eingeschaltet

Verbindung entsteht automatisch
```

Zusätzlich:

```text
aktive Verbindung

ESP32 rebootet

Client erkennt Disconnect

Reconnect erfolgt automatisch
```

---

# 64. Dauerlauf

Test:

```text
Client mehrere Stunden oder Tage verbunden
```

Überwachen:

```text
Speicherverbrauch
CPU-Verbrauch
Reconnects
Dateideskriptoren
Logs
```

Es darf kein Leak entstehen.

---

# 65. Connect/Disconnect-Stresstest

```text
connect
disconnect
connect
disconnect
...
```

tausende Male.

Dabei überwachen:

```text
RSS Memory
Heap
File Descriptors
Socket Count
OpenSSL Ressourcen
```

---

# 66. Fehler bei Zertifikatsrotation

Später sollte getestet werden:

```text
altes Client-Zertifikat läuft ab

neues Zertifikat wird installiert

Anwendung wird neu gestartet

Verbindung funktioniert
```

ohne Neu-Kompilierung des Clients.

Das ist ein wichtiger Vorteil der externen Zertifikatsdateien.

---

# 67. Deployment

Beispiel:

```text
/usr/local/bin/fountainer_client

/etc/fountainer/client.json

/etc/fountainer/certs/root_ca.crt

/etc/fountainer/certs/client.crt

/etc/fountainer/private/client.key
```

---

# 68. Eigener Linux-Benutzer

Für Produktionsbetrieb empfohlen:

```text
User:
fountainer

Group:
fountainer
```

Die Anwendung sollte nicht als `root` laufen, sofern dafür kein technischer Grund besteht.

---

# 69. Dateirechte

Beispiel:

```text
/etc/fountainer/client.json
0640

/etc/fountainer/certs/root_ca.crt
0644

/etc/fountainer/certs/client.crt
0644

/etc/fountainer/private/client.key
0600
```

Private Key:

```text
Owner: fountainer
```

---

# 70. systemd

Später kann die Anwendung als Service laufen.

Beispielkonzept:

```text
fountainer-client.service
```

mit:

```text
User=fountainer

ExecStart=/usr/local/bin/fountainer_client \
          /etc/fountainer/client.json

Restart=on-failure
```

Der interne Reconnect bleibt trotzdem sinnvoll, da nicht jeder Netzwerkfehler einen Prozessneustart rechtfertigt.

---

# 71. Trennung von systemd Restart und Netzwerk-Reconnect

```text
temporärer Netzwerkfehler
       │
       ▼
interner Reconnect
```

aber:

```text
Fataler Prozessfehler
       │
       ▼
Prozess beendet
       │
       ▼
systemd Restart
```

Diese beiden Mechanismen sollten nicht miteinander verwechselt werden.

---

# 72. Spätere Unterstützung mehrerer Geräte

Die Architektur sollte nicht verhindern, dass später mehrere ESP32-Geräte gleichzeitig verbunden werden.

Beispiel:

```text
Application
    │
    ├── ConnectionManager FNT-000001
    ├── ConnectionManager FNT-000002
    ├── ConnectionManager FNT-000003
    └── ...
```

Jeder Manager besitzt:

```text
eigene WSS-Verbindung
eigenen Session-State
eigene TX Queue
eigene Protokollinstanz
```

Dies muss in der ersten Version noch nicht implementiert werden.

Die Klassen sollten aber nicht unnötig als globale Singletons gebaut werden.

---

# 73. Keine globalen Netzwerkobjekte

Nicht empfohlen:

```cpp
global WssClient
global Socket
global SSL Context mit veränderlichem Session State
```

Besser:

```text
Application besitzt Komponenten

ConnectionManager besitzt Connection

Session State ist objektbezogen
```

Dadurch bleibt Multi-Device-Unterstützung möglich.

---

# 74. Spätere Fountain-Protokollintegration

Wenn die Transportbasis stabil ist, kann die nächste Schicht ergänzt werden.

```text
WssClient
    │
    ▼
FountainProtocolHandler
    │
    ├── JSON Parser
    ├── Envelope
    ├── hello
    ├── hello_ack
    ├── ota_check
    ├── Nonces
    ├── HMAC
    ├── Sequence
    ├── dp_read
    ├── dp_write
    └── commands
```

Die Transportkomponenten bleiben dabei unverändert.

---

# 75. Entwicklungsphasen

## Phase 1 – Projektgrundgerüst

Implementieren:

```text
CMake
main.cpp
Application
Config
Logging
```

Ziel:

```text
Programm startet
Konfiguration wird geladen
Programm beendet sich sauber
```

---

## Phase 2 – TLS

Implementieren:

```text
TlsContext
CA Loading
Peer Verification
Client Cert
Client Key
mTLS
```

Ziel:

```text
TLS-Verbindung zum ESP32 möglich
```

Noch ohne WebSocket-Protokoll.

---

## Phase 3 – WSS

Implementieren:

```text
Boost.Beast WebSocket
TLS Stream
WebSocket Handshake
Text Frames
Close Handling
```

Ziel:

```text
stabile WSS-Verbindung
```

---

## Phase 4 – WssClient kapseln

Netzwerkdetails vollständig in:

```text
WssClient
```

verschieben.

API:

```text
connect
disconnect
send
on_message
on_connected
on_disconnected
on_error
```

---

## Phase 5 – Connection State Machine

Implementieren:

```text
Resolving
Connecting
TlsHandshake
WebSocketHandshake
Connected
Closing
ReconnectWait
```

---

## Phase 6 – TX Queue

Implementieren:

```text
serialisierte WebSocket Writes
begrenzte TX Queue
Fehlerbehandlung
```

---

## Phase 7 – Reconnect

Implementieren:

```text
Backoff
Reconnect Timer
temporäre Fehler
permanente Fehler
```

---

## Phase 8 – Signalhandling

Implementieren:

```text
SIGINT
SIGTERM
sauberes Shutdown
```

---

## Phase 9 – Debug Protocol Handler

Implementieren:

```text
IProtocolHandler
DebugProtocolHandler
```

Damit ist die Trennung zwischen Transport und späterem Fountain-Protokoll vollständig.

---

## Phase 10 – Tests und Stabilisierung

Testen:

```text
TLS
mTLS
Disconnect
Reconnect
ESP32 Reboot
WLAN-Ausfall
falsche Zertifikate
Dauerbetrieb
Connect/Disconnect Stress
```

---

# 76. Ergebnis der Framework-Basis

Am Ende dieser Phase soll die Anwendung Folgendes können:

```text
./fountainer_client /etc/fountainer/client.json
             │
             ▼
      Konfiguration laden
             │
             ▼
        Root CA laden
             │
             ▼
   Client-Zertifikat laden
             │
             ▼
       Client-Key laden
             │
             ▼
          TCP Connect
             │
             ▼
       TLS / mTLS Handshake
             │
             ▼
       Server validieren
             │
             ▼
      WebSocket Handshake
             │
             ▼
           CONNECTED
             │
         ┌───┴───┐
         ▼       ▼
        RX       TX
         │       │
         └───┬───┘
             ▼
     DebugProtocolHandler
             │
             ▼
       Reconnect bei
       temporären Fehlern
```

---

# 77. Bewusste Nicht-Ziele der Basis

Noch nicht Bestandteil:

```text
Fountain-v2.2 State Machine

hello / hello_ack

OTA Negotiation

JSON Message Schema

HMAC Signing

Nonce Handling

Sequence Counter

Replay Protection

dp_read

dp_write

commands

log_read

device alerts
```

Diese Funktionen werden erst auf der stabilen Transportbasis implementiert.

---

# 78. Zentrale Designregeln

1. C++20 verwenden.
2. CMake als Build-System verwenden.
3. Asynchrones Netzwerkmodell verwenden.
4. Boost.Asio für Event Loop und Netzwerk verwenden.
5. Boost.Beast für WebSocket verwenden.
6. OpenSSL für TLS und Zertifikate verwenden.
7. WSS statt unverschlüsseltem WS verwenden.
8. mTLS für Produktionszugriffe bevorzugen.
9. Jeder Linux-Client erhält idealerweise ein eigenes Zertifikat.
10. Client Private Keys werden nicht in die Binary eingebettet.
11. Private Keys werden nicht in Git gespeichert.
12. Private Keys werden nur über Dateipfade konfiguriert.
13. Server-Zertifikate werden vollständig validiert.
14. Netzwerkcode kennt das Fountain-Protokoll nicht.
15. WebSocket Writes werden serialisiert.
16. TX Queues werden begrenzt.
17. Verbindungszustände werden explizit modelliert.
18. Temporäre Fehler führen zu kontrolliertem Reconnect.
19. Permanente Zertifikats-/Konfigurationsfehler führen nicht zu schnellem Endlos-Reconnect.
20. SIGINT und SIGTERM führen zu sauberem Shutdown.
21. Architektur bleibt für mehrere Geräte instanzierbar.
22. Keine globalen veränderlichen Connection-Singletons.
23. Secrets werden niemals geloggt.
24. Transportbasis wird vollständig getestet, bevor Fountain v2.2 integriert wird.

---

# 79. Zusammenfassung

Der `fountainer_client` wird zunächst als robustes Linux-C++-Framework für sichere WSS-Verbindungen zum ESP32-S3 aufgebaut.

Die Basis besteht aus:

```text
C++20
CMake
Boost.Asio
Boost.Beast
OpenSSL

Config
TlsContext
WssClient
ConnectionManager
Connection State Machine
TX Queue
Reconnect
Signalhandling
Logging
Protocol Interface
```

Für die empfohlene mTLS-Variante benötigt die Linux-Anwendung:

```text
root_ca.crt
client.crt
client.key
```

Diese werden zur Laufzeit aus geschützten Dateien geladen.

Der ESP32 sollte für seine neue WSS-Serverrolle ein geeignetes Server-Zertifikat besitzen.

Der Linux-Client besitzt ein eigenes Client-Zertifikat.

Beide Zertifikate werden von einer kontrollierten Fountainer-CA ausgestellt.

Erst wenn TLS, WSS, Reconnect, Shutdown und Zertifikatsverwaltung stabil funktionieren, wird das eigentliche Fountain-v2.2-Protokoll als separate Schicht ergänzt.
