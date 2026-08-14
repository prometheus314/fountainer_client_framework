# fountainer_client_framework

Linux-C++-Framework-Basis fuer die Verbindung zum lokalen `firmware_server`
des ESP32-S3 (Fountainer). Diese Stufe stellt ausschliesslich die
**Transport-, Sicherheits- und Verbindungsinfrastruktur** bereit —
WSS + mTLS, Reconnect, sauberes Shutdown. Die Fountain-v2.2-Protokollschicht
(hello, HMAC, dp_read, ...) folgt spaeter als eigene Schicht ueber
`IProtocolHandler`.

Konzept: [Entwuerfe/fountainer_client_framework_basis.md](Entwuerfe/fountainer_client_framework_basis.md)
Abstimmung mit der Firmware: `fountainer_firmware/Entwurf/firmware_server_umsetzungsplan.md`
(Abschnitt „Konsistenz mit fountainer_client").

## Architektur

```
Application → ConnectionManager → WssClient → Beast/Asio/OpenSSL
                     │
              IProtocolHandler (Basis: DebugProtocolHandler)
```

- `WssClient` kennt keine Fountain-Nachrichtentypen (Konzept §4).
- Single-Thread: alles laeuft auf `io_context.run()` im Main-Thread.
- Pro Verbindungsversuch wird eine frische `WssClient`-Instanz erzeugt;
  der `ConnectionManager` entscheidet ueber Reconnect/Backoff/Stopp.

## Verbindliche Abweichungen von den Konzept-Beispielen

Aus dem Umsetzungsplan Firmware-Server:

- **Port 4443** (nicht 8443) — `wss://<geraete-ip>:4443/ws`
- **TX-Frames <= 4096 B** (`kMaxTxFrameSize`, Geraet erzwingt
  LOCAL_MAX_FRAME_SIZE); RX-Limit 64 KiB
- **Hostname-Verifikation** `tls.verify_hostname`: `"auto"` (Default) prueft
  nur bei Domain-Endpunkten; bei IP-Verbindungen gilt CA-Pinning ohne
  Hostname-Check. `"on"`/`"off"` erzwingen das Verhalten. JSON-Bool wird
  auf on/off abgebildet.
- Subprotocol `fountain`, nur Text-Frames, **kein Bearer-Header**.

## Ausfuehrung in Docker (Standard)

Die gesamte Applikation laeuft im Container; Quellcode, Konfiguration und
Zertifikate kommen per Volume:

- `.` → `/app` (Quellcode + Config)
- `../DO_NOT_COMMIT/CA` → `/certs` (Testbed-PKI, read-only)
- Named Volume `fcf_build` → `/app/build` (CIFS/Netzwerk-Share verliert
  Exec-Bits — das Binary muss in einem Docker-Volume liegen)

```bash
docker compose build
docker compose up -d test-server        # lokaler mTLS-WSS-Echoserver
docker compose up client                # bauen + starten (client.docker.json)

docker compose run --rm client build    # nur kompilieren
docker compose run --rm client test     # Unit-Tests (ctest)

# gegen das echte Geraet (sobald der firmware_server existiert):
CLIENT_CONFIG=/app/config/client.json docker compose up client
```

`docker compose stop client` sendet SIGINT (`stop_signal`) und loest das
kontrollierte Shutdown aus (Exit-Code 0).

## Konfiguration

`config/client.docker.json` — lokaler Testserver (`test-server:4443`).
`config/client.json` — Vorlage fuer das Testbed-Geraet (192.168.1.51:4443).
Client-Identitaet: `service-laptop-01` aus `DO_NOT_COMMIT/CA/clients/`
(pro Client eine eigene Identitaet, Konzept §15).

Private Keys: nur Dateipfade in der Konfiguration, niemals Inhalte —
nicht in Git, nicht in Logs (Konzept §14/§52; `.gitignore` blockt
`*.key`/`*.pem`/`*.crt`).

## Tests

```bash
docker compose run --rm client test     # Unit-Tests (Catch2)
bash tools/integration_test.sh          # Ende-zu-Ende auf dem Host
```

Der Integrationstest deckt ab: Unit-Tests, mTLS+WSS+Echo (TX/RX),
Server-Ausfall → Backoff, automatischer Reconnect, SIGINT → Exit 0,
falsche CA → `authentication`-Klassifizierung mit langsamem Retry (300 s,
fuellt keine Auth-Failure-Strikes des Geraets).

ASan/UBSan-Lauf (eigenes Build-Verzeichnis im Container):

```bash
docker compose run --rm --entrypoint bash client -c '
  cmake -S /app -B /tmp/asan -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" &&
  cmake --build /tmp/asan -j4 && /tmp/asan/test/unit_tests'
```

## Fehlerklassifizierung / Reconnect

| Klasse | Ausloeser (Beispiele) | Verhalten |
|---|---|---|
| `temporary` | Geraet aus, Timeout, Reset, WLAN weg, Slots voll | Backoff 1→2→4→...→30 s |
| `protocol` | Antwort ohne WebSocket-Upgrade, falscher Pfad | wie temporary |
| `authentication` | falsche CA, abgelehntes Client-Zertifikat | Retry erst nach 300 s |
| `configuration` / `fatal` | kaputte Dateien (faellt schon beim Start auf) | Stopp, Exit-Code 1 |

## Spaeterer systemd-Betrieb (nativ, ohne Docker)

Das Binary ist dafuer vorbereitet (SIGTERM-Handling, Exit-Codes,
`Restart=on-failure` ergaenzt den internen Reconnect):

```ini
[Service]
User=fountainer
ExecStart=/usr/local/bin/fountainer_client /etc/fountainer/client.json
Restart=on-failure
```

Dateilayout und Rechte: Konzept §17/§67-§69 (`client.key` 0600).

## Bewusste Nicht-Ziele dieser Stufe

Fountain-v2.2-State-Machine, HMAC/Nonces/Sequenzen, dp_read/dp_write,
OTA-Verhandlung, Multi-Device-Betrieb (Architektur laesst ihn zu,
keine globalen Singletons — Konzept §72/§73).
# fountainer_client_framework
