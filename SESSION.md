# SESSION.md — Wissensstand fountainer_client_framework

Stand: 2026-08-14 (Session: Aufbau der Framework-Basis). Dieses Dokument
haelt den vollstaendigen Kontext der Umsetzungs-Session fest, damit eine
Folge-Session ohne Rekonstruktion weiterarbeiten kann.

---

## 1. Auftrag und Quellen

- **Auftrag**: Umsetzung der Beschreibungsdatei
  `Entwuerfe/fountainer_client_framework_base.md` (79 Abschnitte) — eine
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
- Geraete-Config: `config/client.fnt-000001.json` (USB-Devkit, DHCP-IP
  pruefen — zuletzt 192.168.1.101). `config/client.json` ist seit 14.08.
  eine ENTSCHAERFTE Platzhalter-Vorlage; die Produktionspumpe
  esp32-a1b2c3d4e5f6 (192.168.1.51) darf NIE eingetragen werden.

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

## 11a. Fountain-Protokollschicht (NEU, 14.08. — umgesetzt + E2E-verifiziert)

Zweischichtig, damit die Logik ohne Asio testbar ist:
`FountainProtocolHandler` (Asio-Adapter: steady_timer fuer Handshake-
Deadline 15 s/Schritt + 10-s-Request-Timeout, Verdrahtung an
manager.send/close_current) besitzt `FountainSession` (reine
Zustandsmaschine AwaitHello→AwaitProof→Running→Closed mit injizierten
Send/Close/Now-Lambdas; Spiegel von fountain_proto.DeviceSession,
Server-Rolle).

- Neue Dateien: include/fountainer/protocol/{fountain_messages,canonical,
  auth,envelope,fountain_session,fountain_protocol_handler}.hpp + src/
  protocol/-Pendants. fountain_messages.hpp ist eine HANDTRANSKRIPTION der
  META-Tabelle aus fountain_proto/_messages.py (22 Typen) — bewusst kein
  Include von Firmware-Headern.
- canonical.cpp: byte-gleich zu Python json.dumps(sort_keys,kompakt,
  ensure_ascii=False); nlohmann::json (std::map) iteriert bereits sortiert
  — NIE auf ordered_json umstellen! Integrale Floats als Int (cJSON-Regel),
  sonst kuerzester Round-Trip via %.15..17g+strtod-Probe.
- auth.cpp: Spiegel von fountain_proto/auth.py (OpenSSL EVP/HMAC,
  CRYPTO_memcmp, AntiReplay, load_hmac_key_file 64-Hex→32 B; Fehlertexte
  ohne Schluesselinhalt). GOLDEN VECTOR als Unit-Test portiert (Gate!).
- Session-Verhalten: erster Frame != hello → Close 4000; Scheme/Kid-
  Mismatch → hello_ack{accepted:false}+4004; fremde device_id → 4004
  (v1 = genau 1 Schluessel); Proof verifiziert+Anti-Replay → ota_none →
  Running (Erfolgslog "session established"); Running: signierte Inbounds
  verifiziert (Fehler = warn+drop, KEIN Close), Korrelation via
  in_reply_to, dp_read-Smoke (auth=none, unsigniert) nach RUNNING;
  Signierung nur bei META-auth=control (eigener s2c-Seq nur dafuer).
- Config: Sektion "fountain" {device_id, serial, kid, hmac_key_file(=PFAD),
  handshake_timeout_s, dp_read_on_ready}; Sektion fehlt → Debug-Handler
  (Bestandsverhalten). docker-compose mountet ../DO_NOT_COMMIT/
  production_secrets → /secrets:ro. Transport: WssClient::disconnect(code,
  reason) + ConnectionManager::close_current(code,reason) ergaenzt.
- config/client.fnt-000001.json = Devkit-Config (DHCP-IP pruefen!);
  config/client.json ist jetzt ENTSCHAERFTE Vorlage mit Platzhalter-Host
  (vorher zeigte sie auf die Produktionspumpe .51!).
- Unit-Tests: test_canonical/test_auth/test_envelope/test_fountain_session
  + fountain-Faelle in test_config — 51 Faelle/207 Assertions gruen.
- **E2E gegen Devkit FNT-000001 (192.168.1.101) am 14.08. bestanden**:
  "session established (device=fnt-000001, kid=1, fw=4.34.0)" +
  "dp_read snapshot ok (51 datapoints)"; parallel dazu Python-Tool als
  2. Session ok; Cloud-Reports liefen durchgehend weiter.

## 11b. WS-Keepalive (Nachtrag 14.08. abends — D4-Luecke gefunden + gefixt)

Der Devkit-Hard-Reset-Test deckte auf: ein hart resettetes Geraet sendet
kein FIN/RST → der Client hing STUNDENLANG stumm auf einer Half-Open-
TCP-Verbindung (kein Fehler, kein Reconnect). Fix: Beast-WebSocket-
Keepalive in WssClient (on_tls_handshake): `idle_timeout` +
`keep_alive_pings=true` — Ping nach der halben Zeit, Close mit
timeout-Fehler nach Ablauf ohne Traffic → regulaerer Reconnect-Pfad.
Konfig: `connection.idle_timeout_s` (Default 60, 0 = aus), Validierung
>= 0, Test in test_config. Der ESP-IDF-httpd beantwortet WS-Pings selbst
(Control-Frames intern) — Achtung: dadurch zaehlt ein Ping NICHT als
Aktivitaet fuer den 300-s-Idle-Timeout des Geraets; eine ruhende Session
wird also weiterhin alle 5 min vom Geraet geschlossen und sauber neu
aufgebaut (beobachtet, ok).
**Live-Retest bestanden**: Reset-Puls bei stehender Session → nach 30 s
(Ping-Intervall) "Connection reset by peer" → Reconnect nach 1 s →
frische Session inkl. Snapshot 17 s nach dem Reset.

## 11c. Volle Kommando-Oberflaeche + Sequenz-Runner + Fuzzing (14.08. abends)

- **Response-Logging (C1)**: `dispatch_running` loggt jetzt
  dp_write_result/command_result/log_batch/log_ack_result mit
  status/error/readback auf INFO (vorher verschwand der Status im
  pending-Callback -> Schreiberfolg war unsichtbar).
- **Sequenz-Runner (C2)**: `FountainConfig.sequence` (Vektor aus
  {type, body, delay_ms, timeout_s}) + `loop`. Nach RUNNING feuert der Handler
  die Schritte SERIELL (Request -> Antwort/Timeout -> optional delay ->
  naechster; am Ende optional loop). Fire-and-forget-Typen (kein request laut
  META) via send_message + sofort weiter. Damit deckt der Client die volle
  Web-UI-Oberflaeche rein per Config ab (dp_read/dp_write/command/log_read).
  Config-Parsing validiert Typen gegen find_meta (unbekannt = Startfehler).
- **Multi-Client (C3)**: docker-compose Services client_reader/writer/logger/
  commander (Profil `campaign`, `runonly` = kein Rebuild), Rollen-Configs
  `config/fnt-000001.<rolle>.json`. Ablauf: `docker compose run --rm client
  build`, dann `docker compose up client_reader client_writer`. Reader+Writer
  liefen parallel gegen den Devkit (dp_read + dp_write mit Readback) —
  Multi-Client bestaetigt. connect_timeout in den Kampagnen-Configs auf 30 s
  (Latecomer-mTLS-Handshake unter Last).
- **Keepalive-Nebenwirkung**: WS-Ping zaehlt nicht als Aktivitaet fuers
  Geraete-Idle-Timeout (300 s) — ruhende Session wird alle 5 min neu
  aufgebaut (gewollt).
- **Fuzzing-Harness `tools/fuzz_maintenance.py`** (Python, importiert
  fountain_proto als Bibliothek; harte FNT-000001-Sperre, NIE .51): P1 Werte /
  P2 Commands / P3 Protokoll / P4 Parallel-Requests / P5 zwei Sessions
  Konkurrenz / P6 Web-Sim / P7 Flood. Alle gruen; fand 2 Firmware-Bugs
  (Binaerframe-Desync, irrefuehrender command-Fehler) — beide in der Firmware
  gefixt. Der lokale Server hat nur 2 Slots -> `all` am besten gegen frisch
  resettetes Geraet; Einzelphasen jederzeit. Gepaced unter das Rate-Limit
  (5/s), Conn mit Reconnect-Retry.
- Tests: 222 Assertions / 54 Faelle gruen (Sequenz-Parsing ergaenzt).

## 11. Offene Punkte / naechste Schritte

1. (erledigt, s. 11a/11b — inkl. Konsolen-Sichtung nach USB-Reattach und
   Devkit-Hard-Reset→Reconnect live verifiziert).
2. **AP6-Gegenstuecke**, sobald die Firmware Local_*-DPs liefert
   (Enabled-Gate NVS 501, LOCAL_*-Logevents): Client kann log_read/
   log_read_prev bereits signieren (META vorhanden), UI/CLI fehlt.
3. Optional offen aus dem Konzept: Dauerlauf-/Stresstests (§64/§65,
   100er/1000er Connect-Zyklen), Heartbeat/idle_timeout (spaeter Fountain-
   Heartbeat), Exponential-Backoff-Jitter (§34 „optional"), systemd-Unit
   als Datei (im README nur dokumentiert), Multi-Device (§72).
4. CMake-Dev-Warnung CMP0167 (FindBoost deprecated) ist kosmetisch;
   bei Gelegenheit auf `find_package(Boost CONFIG …)` umstellen.
5. Der Testserver prueft den Upgrade-Pfad `/ws` nicht (akzeptiert jeden
   Pfad) — der echte firmware_server wird strenger sein.

## 12. Framework-Umbau (16.08. — api_concept_client.md umgesetzt)

Kompletter Umbau nach `Entwuerfe/api_concept_client.md` (Plan:
`Entwuerfe/umbau_plan.md`). Aus dem Testprogramm wurde eine Bibliothek:

- **Neue Struktur**: `fountainer_core` (asio-frei: Result/Error, Security/
  CredentialProvider, EventBus, Datenpunkte, ControllerSession,
  RequestDispatcher, Commands/Logs/Maintenance) + `fountainer_client`
  (WssTransport auf Beast, Client-Fassade mit eigenem IO-Thread, config) +
  `fountainer-cli` (apps/) + 3 examples/.
- **Geloescht**: application.*, network/* (wss_client, connection_manager,
  connection_state, connection_error, backoff), security/tls_context,
  protocol/{protocol_handler,debug_protocol_handler,
  fountain_protocol_handler,fountain_session}. `config.{hpp,cpp}` blieb als
  Datei-Convenience (CLI mappt Config -> Client; Docker-Configs kompatibel).
- **Generierter Katalog**: tools/generate_datapoints.py liest
  fountainer_firmware dp_list.def (104 DPs) + tools/client_poll_policy.json
  (Poll-Klassen als CLIENT-Policy) -> include/fountainer/datapoints/
  generated.hpp (eingecheckt; --check fuer CI). Schema-Hash a37abc6c...
- **Firmware-Fakten verifiziert** (Abschn. 0 im Umbauplan): U64 = Hex-String!
  LOCAL_SERVER_MAX_CLIENTS jetzt 1 (nicht mehr 2)! names=[] lokal nur 53
  VOLATILE; log_batch-Felder/Byte-Budget; Kommandos inkl. wd_fault/
  link_fault (Diagnose hinter enable_test_commands).
- **Dispatcher**: pro Request Deadline + erlaubte Antworttypen (ota_check ->
  {ota_none, ota_available}), Prioritaeten (SafetyControl..Background),
  Token-Bucket 4/s Burst 8, Coalescing, fail_all bei Disconnect.
- **Poller**: ein Scheduler, Raster-Drift-frei (verpasste Zyklen werden
  uebersprungen), kein Aufstauen (in-flight -> skip), Fountain-Keepalive
  240 s (dp_read System_Uptime) — WS-Ping zaehlt fuers Geraete-Idle nicht.
- **Client**: connect() erst bei RUNNING; Reconnect nur nach erstem Ready
  (Erstfehler scheitern sichtbar), Backoff 1->2->4..60 + Jitter, Auth-Fehler
  fester 300-s-Abstand; Blocking-API vom IO-Thread -> InvalidState statt
  Deadlock; Security nach connect() gesperrt (lock()).
- **Fake-Device** tools/fake_device.py (Geraeterolle, fountain_proto aus
  fountainer_server als Referenz; mTLS, 1 Slot, VOLATILE-Eigenheit,
  gekuerzte Log-Batches max 40, --push). test/fixtures/fake_device.hmac =
  oeffentlicher Golden-Key 000102..1f.
- **Tests**: 86 Faelle / 793 Assertions (auch ASan/UBSan) + tools/
  integration_test.sh 7/7 gruen (Fake-Device): connect==RUNNING, read-all
  104, Write/Readback/Rejection, Log-Pagination ueber letzten empfangenen
  Record, command, Reconnect.
- **Geraetelage 16.08.**: USB-Devkit fnt-000001 (192.168.1.101) auf
  Nutzeranweisung NICHT verwenden. Produktivgeraet esp32-a1b2c3d4e5f6
  (000001C0C01FA82A, 192.168.1.51) ist Cloud-online, aber Port 4443 ZU
  (Firmware ohne local_server / ohne Factory-TLS) -> Hardware-E2E offen,
  bis 4443 dort erreichbar ist. KEIN Firmware-Upgrade erlaubt.
- Offene Punkte: Hardware-E2E (Safe-Matrix Konzept §25.1 + Restore-Guard),
  AcceptedWssTransport/DeviceRegistry (Backend), Qt-Adapter, Coroutinen.

## 13. API-Review-Iteration 2 (16.08. — Senior-Durchsicht)

Befunde + Fixes vollstaendig in `Entwuerfe/umbau_plan.md` §5 (R1-R12).
Wichtigste Punkte:
- **R1 Bug**: connect() bei bereits Ready/Closing blockierte endlos ->
  Ready antwortet sofort mit ConnectionInfo, Closing mit InvalidState.
- **R2 Bug**: Busy-Wait/Data-Race auf io_thread_id -> std::promise.
- **R3**: EventBus-/Manager-Subscriptions halten Impl jetzt weak (shared
  Impl); Token darf den Client ueberleben (Regressionstests + ASan).
- **R4**: RequestSpec.timeout ist optional; Default kommt aus
  ClientOptions::default_request_timeout (war tote Option).
- **R6**: async_disconnect() neu; disconnect() wartet bis WIRKLICH zu
  (Disconnect-Waiter); laufende Dial-Versuche werden storniert (dialer-
  Member + cancel()).
- **R7**: Client::builder(...).with_tls/with_hmac/.../build() ->
  Result<Client>; Client ist movable; build() validiert Dateien sofort.
- **R8**: log::set_sink() — Library-Logging injizierbar (Konzept §32).
- **R9**: detail::sync_wait ersetzt 4x kopierte mutex/cv-Wrapper.
- **R10**: FixedCredentialProvider ohne Geraetebindung — Identitaet prueft
  NUR die Session (Reihenfolge set_hmac/set_expected_device egal).
- **R12**: manueller connect() im Backoff storniert den Reconnect-Timer.
- kMaxControlFrameBytes (4096) als Konstante im Protokollkern (R5).
- Stand: 92 Faelle/810 Assertions gruen (inkl. ASan/UBSan),
  Integrationstest 7/7 gruen. ACHTUNG Build-Falle: CIFS-Attributcache kann
  make-Inkrementalbuilds im Container taeuschen — bei "undefined reference"
  nach Edits build-Volume leeren und neu konfigurieren.

## 14. Hardware-E2E am Devkit + Iteration 3 (16.08.)

- USB-Devkit fnt-000001 wieder freigegeben und getestet (Slot war frei).
- NEU: DatapointRestoreGuard (§25.4), datapoints/constraints.hpp (Spiegel
  von dp_constraints_ok: Druckkette/Zeitenkette/ReportInterval — haengt in
  validate_staged + validate_constraints), CLI-Verb `raw`, Target
  `hardware_test` (test/hardware/Test.cpp, 73 Checks ueber die Public API).
- Live gefundene Client-Fixes: float/double-Grenzenvergleich im Codec
  (0.01-min-Fall), Log-read_all mit 1 Retry/Seite + 64er-Seiten.
- FIRMWARE-BEFUNDE: (1) lokaler Server verliert WS-TX-Frames > ~10 KB
  (log_read max_records>=110 bleibt ohne Antwort; Budget 24 KB lokal
  unerreichbar); (2) lokales dp_read ohne unknown-Liste (unknown_out=NULL);
  (3) System_* nur im 5-s-Monitorzyklus aktuell.
- Testergebnis Devkit: 73 PASS / 0 FAIL / 0 WARN / 2 SKIP; Baseline (43 RW-
  Punkte) atomar restauriert und final verifiziert. Unit 93/817 (ASan ok),
  Fake-Device-Integration 7/7.

## 15. Lehrbeispiel src/Example.cpp (16.08.)

Auf Nutzerwunsch: `src/Example.cpp` (CMake-Target `example_class`) — EINE
kommentierte Klasse `DeviceExample`, die die komplette API vorfuehrt:
Builder/connect (== RUNNING), ConnectionInfo, typisierte/Multi-/dynamische
Reads, Tabelle ALLER 104 Datenpunkte mit Katalog-Metadaten + Live-Werten
(Passwort-Punkte maskiert via PollClass::Disabled), Cache, Subscriptions,
Polling, Writes einzeln/Batch mit RestoreGuard, Staging/Commit +
Cross-Field-Validierung, Kommandos, Logs inkl. Pagination, Events, Raw +
Metriken, disconnect. Live gegen das Devkit verifiziert (voller Durchlauf,
Baseline restauriert). Aufruf:
docker compose run --rm --entrypoint "" client \
    /app/build/example_class /app/config/client.fnt-000001.json

## 16. Nachtrag 2026-09-23 (fountainer_project)

- `generated.hpp` neu generiert: 126 Datenpunkte (fw 4.40.x: Fon_Pump_Command,
  Can_*), Schema 0ed6ba7b78bf343a720ff33e23b02196; `--check` war rot. Nicht
  committet. Externe Nutzung des Frameworks als CMake-Subprojekt
  (EXCLUDE_FROM_ALL) siehe `../fountainer_project/samples/cpp_local/`.
- Live gegen FNT-000003 (192.168.1.50): Reads avg 21 ms, Churn-Zyklus ~3,5 s,
  1/20 Handshake-Timeout unter Web+CAN-Last (bekanntes Latecomer-Verhalten).

## 17. Arbeitspaket 07.11.26, Aufgabe 1: Testabdeckung (2026-11-07)

- NEU `build.sh`: Out-of-tree-Build in `~/.cache/fountainer_build/client_framework`
  (SHARE = CIFS ohne Exec-Bit, Binaries starten dort nicht) + ctest nach
  JEDEM Build; `--asan` (zweites Build-Verzeichnis `-asan`), `--hw <cfg>`
  (mit Sperre gegen die Produktionspumpe 192.168.1.51), `--docker`, `--clean`,
  `--release`, `--no-tests`. Aufruf immer `bash build.sh` (kein Exec-Bit).
- Produktionsnaht fuer netzfreie Client-Tests: `transport::DialerFactory`/
  `PostFn` (text_transport.hpp), `Client::Builder::with_transport_factory()`,
  `SecurityConfiguration::validate(require_tls)` (ohne TLS nur bei eigenem
  Transport), `ReconnectOptions::next_delay()` (Backoff-Mathematik testbar).
- `test/support/fake_transport.hpp`: FakeTransport/FakeDevice/FakeNetwork;
  10 neue Testdateien (s. README-Tabelle). Zaehlungen in test_datapoints auf
  126/74/52/70/52/4 + Schema-Hash gehoben; Drift-Test gegen dp_list.def.
- BUG gefunden+behoben (session.cpp): handle_proof() verbrauchte den
  Replay-Zaehler und dispatch_running() prueften denselben Frame noch einmal
  -> jeder verifizierte erste Frame != ota_check wurde als "replay" verworfen.
  Jetzt `dispatch_running(message, already_verified=true)`.
- Beobachtungen (kein Code geaendert): kein WO-Datenpunkt und kein I32 im
  Katalog; msg_ids zaehlen alle Requests, auth.seq nur signierte.
- Stand: 198 Testfaelle / 3773 Assertionen, ASan/UBSan gruen.
  Integrationstest `tools/integration_test.sh` auf 126 Datenpunkte angepasst,
  in dieser Session NICHT ausgefuehrt (Docker-Build).
