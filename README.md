# fountainer_client_framework

C++20-**Framework** (Boost.Asio/Beast, OpenSSL, nlohmann-json) für den
Fountain-v2.2-Protokollzugriff auf Fountainer-Geräte (ESP32-S3): lokal per
**WSS + mTLS** auf Port 4443, später wiederverwendbar im Backend über
akzeptierten Verbindungen. Die frühere Testprogramm-Struktur
(`Application` + JSON-`sequence`) ist durch eine typsichere Bibliotheks-API
ersetzt.

Konzept: [Entwuerfe/api_concept_client.md](Entwuerfe/api_concept_client.md) ·
Umbauplan: [Entwuerfe/umbau_plan.md](Entwuerfe/umbau_plan.md) ·
Firmware-Gegenstelle: `fountainer_firmware/src/network/local_server`

---

## Die API in 30 Sekunden

```cpp
#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

Client client{Endpoint{"192.168.1.51"}};          // Port 4443, /ws, "fountain"

client.security().set_tls(TlsCredentials::mutual_tls(
    "ca.crt.pem", "client.crt.pem", "client.key.pem",
    EndpointIdentityPolicy::VerifyCertificateChainOnly));   // IP + private CA
client.security().set_hmac(*HmacCredentials::from_file("1", "device.hmac"));

auto info = client.connect();          // Erfolg == Fountain-Session RUNNING
if (!info) { std::cerr << info.error().to_string() << '\n'; return 1; }

auto p = client.datapoints().read(dp::Fon_Current_Pressure);   // Result<float>

auto wr = client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
if (wr && !wr->applied()) { /* Remote-Rejection — KEIN Transportfehler */ }

client.polling().every(1s, dp::Fon_Current_Pressure, dp::Fon_Current_State);
client.polling().every(5s, dp::System_RSSI, dp::System_Uptime);
client.polling().start();

auto sub = client.datapoints().subscribe(
    dp::Fon_Current_Pressure,
    [](const DatapointChange<float>& c) { update_view(c.value); });
```

Alternativ als Builder (immutable Konfiguration, Konzept §8.3):

```cpp
auto built = Client::builder(Endpoint{"192.168.1.51"})
                 .with_tls(TlsCredentials::mutual_tls(ca, crt, key))
                 .with_hmac(*HmacCredentials::from_file("1", "device.hmac"))
                 .with_reconnect({.enabled = true, .max_delay = 60s})
                 .build();          // Result<Client>: Konfigfehler kommen HIER
if (!built) { /* built.error() */ }
Client client = std::move(*built);
```

Weitere Lifecycle-Bausteine: `async_connect()`/`async_disconnect()`
(`disconnect()` wartet, bis die Verbindung wirklich zu ist) und
`log::set_sink(...)`, um das Library-Logging in die Anwendung umzuleiten.

Kernprinzipien (Konzept §6):

- **`connect()` gilt erst bei Fountain-`RUNNING`** — die Firmware ignoriert
  `dp_write`/`command`/`log_*` davor.
- **`Result<T>`/`Error` statt `null`-JSON**; Remote-Rejection (`rejected`) ist
  ein Ergebnis (`applied() == false`), kein Fehler.
- **Typisierte Datenpunkte** aus `dp_list.def` generiert; ein Write auf einen
  RO-Punkt ist ein **Compile-Fehler** (`WritableDatapoint`-Concept).
- **`read()` = Netz, `cached()` = lokal, `stage()`/`commit()` = Editor** —
  kein Getter mit verstecktem Netzwerkzugriff. `validate_staged()` /
  `validate_constraints()` prüfen Einzelgrenzen **und** die
  Cross-Field-Regeln der Firmware (`dp_constraints_ok`-Spiegel,
  `datapoints/constraints.hpp`) schon vor dem Netzwerk;
  `DatapointRestoreGuard` sichert/restauriert Baselines für Wartung und
  Tests (RAII).
- **Ein Poll-Scheduler** statt eines Timers pro Datenpunkt: Coalescing, Prioritäten
  (Pump-Off überholt Polling), Rate-Budget unter den 5 Frames/s der Firmware,
  Fountain-Keepalive gegen deren 300-s-Idle-Timeout.

## Architektur

```
Anwendung (CLI / Qt / Backend)
        │
fountainer::Client                          libfountainer_client
  datapoints() polling() commands()          (Beast-WSS-Transport,
  logs() maintenance() events() raw()         eigener IO-Thread)
        │
DatapointManager · DatapointPoller
CommandService · LogService · EventBus      libfountainer_core
        │                                    (asio-frei, unit-testbar,
ControllerSession ── RequestDispatcher        Backend-wiederverwendbar)
  handshake · HMAC · replay · correlation
        │
ITextTransport ── WssTransport (Dialer) | FakeTransport | Accepted… (später)
```

**Rolleninversion:** Das Gerät bleibt Fountain-**DEVICE** (sendet `hello`,
signiert c2s); dieses Framework ist Transport-Client, aber Fountain-
**CONTROLLER** — `hello_ack` (server_nonce, kid), verifiziert den signierten
`ota_check`-Proof, antwortet `ota_none` (lokal, `NoUpdatePolicy`), signiert
Control-Nachrichten (HMAC-SHA256, Anti-Replay).

### Verzeichnisse

| Pfad | Inhalt |
|---|---|
| `include/fountainer/` | Public API (`client.hpp`, `result.hpp`, `security.hpp`, …) |
| `include/fountainer/datapoints/` | `generated.hpp` (126 DPs, **generiert**), Katalog, Codec, Manager, Poller |
| `include/fountainer/protocol/` | Session, Dispatcher, Auth (Golden Vector), Envelope, META-Tabelle |
| `include/fountainer/transport/` | `ITextTransport`, `DialerFactory` (Transport-Injektion fuer Tests/Backend), Beast-WSS-Implementierung |
| `apps/fountainer-cli/` | CLI-Werkzeug auf der Public API |
| `examples/` | `simple_client`, `polling_client`, `config_editor` |
| `src/Example.cpp` | kommentiertes Lehrbeispiel (`example_class`): die komplette API in einer Klasse, von `connect()` bis `disconnect()` |
| `tools/` | `generate_datapoints.py`, `client_poll_policy.json`, `fake_device.py`, `integration_test.sh`, `fuzz_maintenance.py` |
| `test/` | Catch2-Unit-Tests (s. u.), `support/fake_transport.hpp` (In-Memory-Geraet), `hardware/Test.cpp` |
| `build.sh` | Out-of-tree-Build + Unit-Tests in einem Schritt (`--asan`, `--hw <cfg>`, `--docker`) |

### Generierter Datenpunktkatalog

`dp_list.def` der Firmware ist die **einzige Quelle der Wahrheit**:

```
python3 tools/generate_datapoints.py            # erzeugt generated.hpp neu
python3 tools/generate_datapoints.py --check    # CI-Pruefung auf Aktualitaet
```

Die Poll-Klassen (Realtime 1 s / Status 5 s / Config 60 s / OnConnect /
Disabled) sind **Client-Policy** und liegen im Overlay
`tools/client_poll_policy.json`, nicht in `dp_list.def`. `generated.hpp`
trägt einen Schema-Hash (`kDatapointSchemaHash`) für Mismatch-Erkennung.

## Verbindliche Firmware-Eckdaten

- `wss://<geräte-ip>:4443/ws`, Subprotocol `fountain`, **mTLS Pflicht**,
  **nur Text-Frames**, **1 Client-Slot** (`LOCAL_SERVER_MAX_CLIENTS=1`).
- TX ≤ **4096 B** (größere Frames töten die Session), RX bis 64 KiB
  (Log-Batches ≤ ~24 KB Nutzdaten).
- Rate-Limit 5 Frames/s (Burst 20, 3 Strikes/10 s ⇒ Disconnect) — das
  Dispatcher-Budget bleibt mit 4/s (Burst 8) darunter.
- Idle-Timeout **300 s ohne empfangenen Frame**; WS-Pings zählen nicht ⇒ der
  Poller sendet nach 240 s Stille einen Fountain-Keepalive
  (`dp_read System_Uptime`).
- `dp_read` mit `names=[]` liefert lokal **nur die 53 VOLATILE-Punkte** ⇒
  `read_all()` sendet immer alle Namen explizit (aktuell 126).
- `U64`-Datenpunkte reisen als **16-stelliger Hex-String**
  (`Device_Serial_Number` = `000001C0C01FA82A`), `STR` < 64 Bytes,
  `BOOL` als echtes JSON-Bool.
- Kommandos: `set_state{On,Off,Auto,Manual}`, `turn_on_duration`
  (30-s-Schritte), `restart`, `reboot`; Diagnose `wd_fault`/`link_fault` nur
  über `maintenance().diagnostics()` + `ClientOptions::enable_test_commands`.

## Bauen & Testen

Jeder Build fuehrt die Unit-Tests aus (Arbeitspaket 07.11.26, Aufgabe 1):

```bash
bash build.sh                 # Debug-Build + ctest   -> ~/.cache/fountainer_build/client_framework
bash build.sh --asan          # zusaetzlich ASan/UBSan-Build + Tests
bash build.sh --release --no-tests
bash build.sh --hw config/client.esp32-441bf6cef784.json   # + Hardware-Test am Devkit
FOUNTAINER_BUILD_DIR=/tmp/fb bash build.sh                 # anderes Build-Verzeichnis
```

Das Build-Verzeichnis liegt bewusst ausserhalb des Quellbaums (der SHARE
ist ein CIFS-Mount ohne Exec-Bit). Abhaengigkeiten auf dem Host: `cmake`,
`ninja` (optional), `libboost-system-dev`, `libssl-dev`,
`nlohmann-json3-dev`, `catch2` (v3).

### Unit-Tests (`test/`)

198 Testfaelle / 3773 Assertions, gruen auch unter ASan/UBSan. Netzfreie
Tests des **kompletten Clients** laufen ueber `Client::Builder::
with_transport_factory()` gegen `test/support/fake_transport.hpp`
(`FakeDevice` spielt die Firmware-Geraeterolle inkl. HMAC-Proof; `FakeNetwork`
skriptet Verbindungsfehler pro Versuch):

| Datei | Inhalt |
|---|---|
| `test_client_reconnect.cpp` | Lifecycle, Zustandsfolge, Backoff 1/2/4 s, Auth-Delay, Disconnect im Backoff, Handshake-Timeout, Request-Timeout, Poller nach Reconnect, unaufgeforderte Reports |
| `test_session_errors.cpp` | Handshake-Fehlerpfade (Schemes, KIDs, Device-Bindung, Replay), Muell im Handshake vs. Betrieb, Frame-Limit, OTA-Angebot signiert, Event-Parsing, Seq-/msg_id-Zaehler |
| `test_dispatcher_priority.cpp` | strikte Prioritaet, FIFO je Stufe, Coalescing, Token-Bucket, max_in_flight, Reentranz, Queue-Timeouts |
| `test_codec_edge.cpp` | exakte Ganzzahlgrenzen, Rundung, NaN/Inf, U64-Hex, Float-Grenzenvergleich, 63-Byte-Strings |
| `test_constraints.cpp` | jede Cross-Field-Regel mit Grenzwerten, Feldzuordnung, `validate_staged()` gegen Cache |
| `test_catalog.cpp` | Katalog-Invarianten und **Drift-Test gegen `../fountainer_firmware/.../dp_list.def`** (wird uebersprungen, wenn der Checkout fehlt) |
| `test_restore_guard.cpp`, `test_security.cpp`, `test_events.cpp`, `test_maintenance.cpp` | RAII-Restore/Move, Credentials/Lock, EventBus-Abmeldung im Callback, Diagnose-Freigabe |
| `test_controller_session.cpp`, `test_dispatcher.cpp`, `test_manager_poller.cpp`, `test_logs_commands.cpp`, `test_auth.cpp`, `test_canonical.cpp`, `test_envelope.cpp`, `test_datapoints.cpp`, `test_config.cpp`, `test_api_review.cpp` | Basis-Tests der Framework-Umbau-Iterationen (Golden Vector, Envelope, Zaehlungen 126/74/52/70/52/4) |

### Docker

```bash
docker compose build
docker compose run --rm client build     # kompilieren -> fcf_build-Volume
docker compose run --rm client test      # Unit-Tests (ctest)

# CLI gegen ein Geraet (Config wie bisher):
CLIENT_CONFIG=/app/config/client.fnt-000001.json \
    docker compose run --rm client runonly info
    # ... read-all | read <name...> | write <name>=<wert...> |
    #     watch [ms] [name...] | logs [all|prev] | command ... |
    #     raw <type> [json]    | script

# Integrationstest gegen das Fake-Device (braucht kein Geraet):
bash tools/integration_test.sh
```

`tools/fake_device.py` emuliert den lokalen Firmware-Server (Geräterolle,
`fountain_proto` als Protokollreferenz, mTLS, 1 Slot, VOLATILE-Eigenheit,
gekürzte Log-Batches, optional `--push` für spontane Reports/Alerts).

**Hardware-Test** (`test/hardware/Test.cpp`, Target `hardware_test`) — die
Safe-Matrix aus Konzept §25/§26 gegen ein echtes Gerät, komplett über die
Public API: Plausibilität aller Datenpunkte, Grenzwerte aller
numerischen RW-Punkte (min/max atomar, Druckkette als konsistente Kette),
Firmware-Negativtests, Staging/Commit, Commands, Log-Pagination,
Polling/Subscriptions, `DatapointRestoreGuard`-Baseline-Restore:

```bash
docker compose run --rm --entrypoint "" client     /app/build/test/hardware_test /app/config/client.fnt-000001.json
```

Stand 16.08. gegen das Devkit (fw 4.34.0): **73 PASS / 0 FAIL**. Dabei
dokumentierte Firmware-Befunde (lokaler Server verliert TX-Frames > ~10 KB;
kein `unknown`-Feld im lokalen `dp_read`; `System_*` nur im 5-s-Zyklus
aktuell) stehen in `Entwuerfe/umbau_plan.md` §6.

Verifikationsstand 2026-08-16 (Iteration 3, s. Umbauplan §5/§6):
93 Unit-Testfälle / 817 Assertions grün (auch unter ASan/UBSan);
Fake-Device-Integrationstest 7/7 grün; Hardware-Test am Devkit
73 PASS / 0 FAIL (inkl. Grenzwerte + Cross-Field-Constraints).
Stand 2026-11-07 (Arbeitspaket Aufgabe 1): 198 Testfälle / 3773 Assertionen
grün, ASan/UBSan grün; dabei gefundener Fehler behoben: ein signierter erster
Frame nach dem Handshake, der kein `ota_check` ist, wurde als Replay verworfen.

## Zertifikate & Schlüssel

Testbed-PKI wird read-only nach `/certs` gemountet (`../DO_NOT_COMMIT/CA`),
Geräte-HMAC-Keys nach `/secrets` — Details in `certs/README.md`. Schlüssel
niemals in Git/Logs/Binary; `test/fixtures/fake_device.hmac` ist der
öffentliche Golden-Vector-Testkey, kein Geheimnis.

## Backend-Ausblick (Konzept §22/§30)

`fountainer_core` kennt keinen Socket: `ControllerSession` +
`RequestDispatcher` + `DatapointManager` arbeiten über `ITextTransport` und
injizierte Uhren. Für das Backend fehlen nur `AcceptedWssTransport`,
`DeviceRegistry` und ein `CredentialProvider` (DB/Vault) — die
Domänen-API (`device.datapoints().cached(...)`) bleibt identisch.
