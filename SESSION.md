# SESSION.md — Wissensstand fountainer_client_framework

Stand: 2026-08-14 (Session: Aufbau der Framework-Basis). Dieses Dokument
haelt den vollstaendigen Kontext der Umsetzungs-Session fest, damit eine
Folge-Session ohne Rekonstruktion weiterarbeiten kann.

---

## 1. Auftrag und Quellen

- **Auftrag**: Umsetzung der Beschreibungsdatei
  `Entwuerfe/fountainer_client_framework_basis.md` (79 Abschnitte) — eine
  Linux-C++-Applikation, die sich per **WSS + mTLS** mit dem geplanten
  lokalen `firmware_server` auf dem ESP32-S3 verbindet. Diese Stufe ist
  **nur Transport-/Sicherheits-/Verbindungsinfrastruktur**; die
  Fountain-v2.2-Protokollschicht (hello, hello_ack, ota_check, dp_read,
  dp_write, command, HMAC, Nonces, Sequenzen, Replay-Schutz) ist bewusst
  NICHT enthalten (Konzept §1/§77).
- **Nachtraege des Nutzers waehrend der Session**:
  1. Der Quellcode der Server-Gegenstelle liegt in `fountainer_firmware`
     (der lokale WSS-Server dort ist Stand heute noch Konzept, s. Abschn. 3).
  2. **Die gesamte Client-Applikation laeuft in Docker** (docker compose);
     Zertifikate, Applikation und Quellcode kommen per Volume/Mount in den
     Container.
- **Verbindliche Abstimmung** mit dem Firmware-Plan:
  `fountainer_firmware/Entwurf/firmware_server_umsetzungsplan.md`,
  Abschnitt „Konsistenz mit fountainer_client". Genehmigter Plan dieser
  Session: `~/.claude/plans/es-gibt-ein-neues-modular-moon.md`.

## 2. Verbindliche Abweichungen von den Konzept-Beispielen

Aus dem Firmware-Umsetzungsplan (dort verbindlich festgelegt):

- **Port 4443** (nicht 8443; 8443 ist der Cloud-Port) — `wss://<ip>:4443/ws`.
- **TX-Frames <= 4096 B** (Geraet erzwingt LOCAL_MAX_FRAME_SIZE 4096);
  RX-Limit grosszuegiger: 64 KiB.
- **Hostname-Verifikation**: Geraete-IP ist DHCP-dynamisch, Server-Zert hat
  keine IP-SAN → CA-Pinning + Peer-Verify AN, Hostname-Check konfigurierbar:
  `tls.verify_hostname` = `"auto"` (Default: nur bei Domain-Endpunkten
  pruefen) | `"on"` | `"off"`; JSON-Bool wird auf on/off abgebildet.
- Subprotocol `fountain`, **nur Text-Frames**, **kein Bearer-Header**,
  keine device_id-Query (Identitaet via mTLS + spaeterem hello).
- **Rollen-Inversion** fuer spaeter: der C++-Client ist Transport-CLIENT,
  aber kuenftiger Fountain-**SERVER** — der spaetere FountainProtocolHandler
  muss `fountain_proto.DeviceSession` (Python, fountainer_server) spiegeln:
  hello empfangen → hello_ack (server_nonce, kid) → signierten
  ota_check-Proof VERIFIZIEREN → ota_none → RUNNING; s2c-Nachrichten
  signieren (HMAC-SHA256, 13-Feld-Kontext, JCS-Kanonisierung mit
  shortest-round-trip-Floats), AntiReplay pro Richtung. Interop-Nachweis:
  Golden-Vektor `fountainer_server/tests/test_auth_golden.py`; Referenzen:
  fountain_proto/session.py, auth.py, DOKU/Protocol_Reference.md.
- HMAC-Key (kid "1") kommt spaeter aus der Produktions-Registry — NIE im
  Klartext in client.json.
- In der Read-only-Phase des Geraets sind signierte „rejected"-Antworten
  auf dp_write/command **regulaer** (kein Fehler/Reconnect).
- Slots voll (Geraet erlaubt max. 2 TLS-Sessions, 3. Client wird
  abgebrochen) ⇒ als *Temporary* einstufen (Backoff).

## 3. Gegenstelle (fountainer_firmware)

- Der lokale WSS-Server AUF dem ESP32 ist noch **nicht implementiert**
  (nur Konzept `Entwurf/firmware_server.md`, Plan AP1-AP8; AP1 in Arbeit).
  In `src/` existieren nur Referenzen in Kommentaren
  (components/clientside_protocol, network/).
- Deshalb vertritt ein **Python-Testserver** (tools/test_server.py) das
  Geraet auf Transportebene: WSS + mTLS gegen die Testbed-CA, Subprotocol
  fountain, sendet "hello from test_server" beim Connect, echot Textframes.
- Endpoint-Vorlage fuers echte Geraet: `config/client.json`
  (192.168.1.51:4443 — Testbed-Geraet esp32-a1b2c3d4e5f6; Serien-Testgeraet
  FNT-000001 haengt an /dev/ttyACM0).

## 4. Architektur (umgesetzt)

```
Application → ConnectionManager → WssClient → Beast/Asio/OpenSSL
                     │
              IProtocolHandler (Basis: DebugProtocolHandler)
```

- `WssClient` kennt keine Fountain-Typen (Konzept §4-Regel).
- **Single-Thread**: alles auf io_context.run() im Main-Thread (§45);
  Strand-Erweiterung bleibt moeglich, keine globalen Singletons (§72/§73).
- **Pro Verbindungsversuch eine frische WssClient-Instanz**
  (shared_ptr + enable_shared_from_this; Beast-Streams werden nicht
  wiederverwendet). Der ConnectionManager erzeugt sie in begin_connect().
- Async-Kette: async_resolve (Timeout via steady_timer, Resolver hat
  keinen eigenen) → tcp_stream::expires_after fuer TCP-Connect und
  TLS-Handshake → danach expires_never + websocket::stream_base::timeout
  (handshake_timeout = connect_timeout, deckt auch Close) → async_handshake.
- SNI nur bei Nicht-IP-Hosts; Hostname-Check via SSL_set1_host.
- Zustaende (§31/§32): Disconnected, Resolving, Connecting, TlsHandshake,
  WebSocketHandshake, Connected, Closing, ReconnectWait (letzter lebt im
  Manager). Uebergaenge werden auf DEBUG geloggt.
- **TX**: deque + write_active-Flag (ein aktiver async_write), Limits
  kMaxTxQueue=100, kMaxTxFrameSize=4096 → send() liefert bool, lehnt ab
  statt Verbindung zu kappen. RX: read_message_max 64 KiB, Binary-Frames
  werden mit WARN verworfen.
- **Fehlerklassifizierung** (§36): enum ConnectionErrorClass
  {Temporary, Authentication, Configuration, Protocol, Fatal}.
  TLS-Handshake-Fehler mit SSL-Kategorie → Authentication; WS-Handshake
  `websocket::condition::handshake_failed` → Protocol; Rest → Temporary.
  Manager: Temporary/Protocol → Backoff (initial×2 bis max, Default
  1→2→4→8→16→30); Authentication → fester 300s-Retry (keine
  Auth-Failure-Strikes des Geraets fuellen!); Configuration/Fatal →
  terminate_handler(1) → Application.stop, Exit-Code 1. auto_reconnect=false
  → terminate_handler(0). Kaputte Dateien fallen schon beim Start
  (load_config/TlsContext werfen std::runtime_error → main faengt → Exit 1).
- Fehler-→Disconnect-Choreografie: WssClient::fail() ruft error_handler
  (Manager merkt sich nur die Klasse) und danach IMMER
  notify_disconnected_once(); die Reconnect-Entscheidung faellt zentral in
  handle_disconnected(). protocol.on_disconnected() nur, wenn vorher
  Connected erreicht war (session_connected-Flag).
- Shutdown (§53/§54): signal_set(SIGINT,SIGTERM) → Application::stop() →
  manager.stop() (stopping-Flag, Timer-Cancel, ws async_close) →
  signals.cancel() → io_context laeuft leer → Exit 0.

## 5. Nutzer-Codestil (WICHTIG fuer Folgearbeiten)

Der Nutzer hat waehrend der Session mehrere Dateien selbst umgeschrieben —
sein Stil ist massgeblich:

- Copyright-Header: `// Copyright (c) 2026 Melowsyne Unipessoal Lda, All
  Rights Reserved.` in jeder Datei.
- Kompakter Stil (K&R-nah, kurze Funktionen, wenige Leerzeilen) statt der
  luftigen Konzept-Formatierung; `#include "fountainer/..."` in cpp-Dateien.
- Logger: `fountainer::log` mit Level {Trace,Debug,Info,Warn,Error},
  `set_level(const std::string&)`, Ausgabe nach **stderr**
  `[HH:MM:SS] [LEVEL] KATEGORIE msg`; Kategorien APP/CONFIG/TLS/NETWORK/
  WEBSOCKET/CONNECTION/PROTOCOL; keine Secrets loggen (§52).
- Config: freie Funktion `load_config(path)`, wirft std::runtime_error
  (keine eigene ConfigError-Klasse); Feld `DeviceConfig::subprotocol`
  (JSON-Key bleibt `websocket_subprotocol`); verify_hostname als String.
- CMake nah am Konzept §55: EIN Executable (keine core-Lib), Boost::system,
  Warnings -Wall -Wextra -Wpedantic -Wshadow (ohne -Wconversion), keine
  Sanitizer im CMake (ASan-Builds extern ueber CMAKE_CXX_FLAGS).
- Der Nutzer (bzw. eine parallele Firmware-Session) arbeitet zeitgleich im
  Ordner — vor jeder Aenderung aktuellen Dateistand lesen. Die zeitweise
  „verschwundenen" Dateien (CMakeLists.txt, logger.*, config.hpp) wurden
  von der parallelen Session auf Nutzeranweisung geloescht und von mir in
  der Nutzer-Fassung wiederhergestellt; aktueller Stand ist committet.

## 6. Docker-Betrieb

- Image (Dockerfile, debian:trixie-slim): g++, cmake, make, libboost-dev,
  **libboost-system-dev** (noetig fuer Boost::system-CMake-Target!),
  libssl-dev, nlohmann-json3-dev, catch2+libcatch2-dev, openssl, python3,
  python3-websockets. Ein Image fuer Client UND Testserver.
- compose-Services:
  - `client` (Container fountainer_client): Mounts `.:/app`,
    `../DO_NOT_COMMIT/CA:/certs:ro`, Named Volume `fcf_build:/app/build`
    (CIFS-Share verliert Exec-Bits → Binary MUSS ins Volume);
    entrypoint `docker/entrypoint.sh` mit Kommandos build|test|run
    (run macht exec → Client ist PID 1); ENV CLIENT_CONFIG (Default
    /app/config/client.docker.json), BUILD_TYPE (Default Debug);
    `stop_signal: SIGINT`, grace 15s → `docker compose stop client`
    testet das saubere Shutdown.
  - `test-server` (fountainer_test_server): tools/test_server.py auf
    0.0.0.0:4443; Server-Zert `/certs/server/server.crt.pem` + Key
    (verschluesselt, Passwort via ENV TLS_KEY_PASSWORD, Default
    change-me — Dummy aus DO_NOT_COMMIT/CA/PASSWORDS.md).
- Aufrufe: `docker compose build` · `up -d test-server` · `up client` ·
  `run --rm client build|test` · gegen Geraet:
  `CLIENT_CONFIG=/app/config/client.json docker compose up client`.
- ACHTUNG: `/tmp` im Container ist pro `docker compose run` fluechtig —
  ASan-Build + Testlauf muessen im selben Aufruf passieren.
- Docker laeuft ohne sudo (Server 29.7.2, Compose v5.4.0); parallel laeuft
  der Cloud-Container `fountain_server` (Ports 8010/8080/8443) — Port 4443
  ist frei, wird aber ohnehin nicht auf den Host publiziert.

## 7. PKI / Zertifikate

- Testbed-CA: `workspace/DO_NOT_COMMIT/CA` → im Container `/certs`.
  - Root-CA: `/certs/root/certs/ca.crt.pem`
  - Client-Identitaet dieses Tools: `/certs/clients/service-laptop-01.crt`
    + `.key` (**unverschluesselt**, CN=service-laptop-01,
    O=Melowsyne Unipessoal Lda, EKU clientAuth) — existierte bereits
    (Firmware-AP1). Weitere Identitaeten:
    `CA/issue_device_cert.sh <identity> <out> v3_client <basename>`.
  - Serverseite Testserver: `/certs/server/server.crt.pem` +
    `server.key.pem` (Key verschluesselt, Passwort change-me).
  - Geraet bekommt Kombi-Zert clientAuth+serverAuth ([v3_device], ein Paar
    pro Geraet) — bewusste Abweichung vom C++-Konzept §19/§20.
- TlsContext: TLS>=1.2, Passwort-Callback liefert leeren String
  (verschluesselte Client-Keys schlagen bewusst sauber fehl),
  SSL_CTX_check_private_key als Konsistenzpruefung.
- Keys nie in Git/Logs/Binary; .gitignore blockt *.key/*.pem/*.crt/*.csr/*.p12.

## 8. Dateibestand (alle committet, git im Projektordner)

```
CMakeLists.txt                 ein Executable + enable_testing/add_subdirectory(test)
Dockerfile, docker-compose.yml, docker/entrypoint.sh
config/client.docker.json      test-server:4443 (Testbetrieb, level debug)
config/client.json             192.168.1.51:4443 (Geraete-Vorlage)
config/client.badca.json       Negativtest (ca_file=/tmp/badca.crt)
include/fountainer/            application, config, logging/logger,
                               network/{wss_client,connection_manager,
                               connection_state,connection_error,backoff},
                               security/tls_context,
                               protocol/{protocol_handler,debug_protocol_handler}
src/                           gleiche Struktur + main.cpp
test/                          CMakeLists (kompiliert config.cpp+logger.cpp
                               direkt mit), test_config.cpp (13 Faelle §60),
                               test_connection_state.cpp (Namen+Backoff)
tools/test_server.py           mTLS-WSS-Echoserver
tools/integration_test.sh      6 Szenarien, Host-seitig (bash aufrufen!)
README.md, certs/README.md, SESSION.md (dieses Dokument)
```

- git: 2 Commits (d5f981a Basis, 7aaef9c Tests/Doku) + core.filemode=false.
- Sicherungskopie ausserhalb des Shares: `~/fcf-backup/` (cp -a, ohne
  build/.git) — nach Aenderungen aktualisieren.
- DebugProtocolHandler hat set_send_function/set_greeting; Application
  verdrahtet ihn mit manager.send und Greeting "ping from
  fountainer_client" → macht den TX-Pfad im Test sichtbar.

## 9. Verifikationsstand (alles gruen, 2026-08-14)

`bash tools/integration_test.sh`:
1. Unit-Tests (ctest; 19 Faelle/53 Assertions, auch unter ASan/UBSan) ✓
2. mTLS+WSS+Echo: TLS verified → WS-Handshake → connected → Greeting raus,
   Server-hello + Echo rein ✓
3. test-server stop → "Host not found" (Docker-DNS entfernt den Namen) als
   temporary → Backoff 1→2→4→8… ✓
4. test-server start → automatischer Reconnect ✓
5. compose stop (SIGINT) → Close-Handshake → "APP stopped", Exit-Code 0 ✓
6. Falsche CA (im Container generiert) → "certificate verify failed
   [authentication]" → "reconnect in 300 seconds" (kein Endlos-Loop) ✓
- ASan-Client-Lauf (15 s, SIGINT): kein Leak-/UB-Report.

## 10. Umgebungs-Eigenheiten (Kurzfassung, Details in Memory)

- `~/SHARE` = CIFS-Automount //fileserver.lab.melowsyne.com/devshare
  (soft, idle-timeout 60s): Exec-Bits/Symlinks gehen verloren → Skripte mit
  `bash …` starten, Builds in Docker-Volumes, git core.filemode=false.
- Kein sudo-Passwort in Sessions verfuegbar → Host-Pakete nicht
  installierbar; alles in das Docker-Image packen.
- VM: Debian 13, 3,9 GB RAM; bekannte Vorfaelle: Kernel-Haenger 2026-08-12,
  Docker-Bridge-Ausfall (compose down/up hilft).
- Cloud-Testbed: Server-VM 192.168.1.12, Pumpe (esp32-a1b2c3d4e5f6,
  192.168.1.51) NIE anfassen; Tests nur FNT-000001. Test-Images NIE nach
  fountainer_server/FIRMWARE_UPDATES/.

## 11. Offene Punkte / naechste Schritte

1. **Fountain-Schicht** (naechste Stufe): FountainProtocolHandler statt
   DebugProtocolHandler — Semantik nach fountain_proto.DeviceSession
   (Rollen-Inversion, s. Abschn. 2); JSON-Lib ist mit nlohmann schon im
   Image; Golden-Vektor als Interop-Test portieren.
2. **Test gegen echtes Geraet**, sobald firmware_server AP3/AP4 stehen
   (config/client.json ist vorbereitet; Container erreicht das LAN via
   Bridge-NAT ausgehend).
3. Optional offen aus dem Konzept: Dauerlauf-/Stresstests (§64/§65,
   100er/1000er Connect-Zyklen), Heartbeat/idle_timeout (spaeter Fountain-
   Heartbeat), Exponential-Backoff-Jitter (§34 „optional"), systemd-Unit
   als Datei (im README nur dokumentiert), Multi-Device (§72).
4. CMake-Dev-Warnung CMP0167 (FindBoost deprecated) ist kosmetisch;
   bei Gelegenheit auf `find_package(Boost CONFIG …)` umstellen.
5. Der Testserver prueft den Upgrade-Pfad `/ws` nicht (akzeptiert jeden
   Pfad) — der echte firmware_server wird strenger sein.
