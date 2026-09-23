# Umbauplan — fountainer_client_framework → Framework-API

**Grundlage:** `Entwuerfe/api_concept_client.md` (38 Abschnitte)
**Stand:** 2026-08-16
**Ziel:** Aus dem heutigen Testprogramm (`Application` + JSON-Config + `sequence`)
wird eine wiederverwendbare, typsichere C++20-Bibliothek, deren Fountain-
Domaenenschicht spaeter unveraendert im Backend (akzeptierte WSS-Verbindungen,
Multi-Device) verwendet werden kann.

---

## 0. Verbindliche Fakten aus der Firmware (verifiziert am 16.08.)

Diese Punkte weichen teils vom Konzept ab oder ergaenzen es — sie sind aus dem
Firmware-Quelltext belegt und binden die Implementierung.

| Thema | Fakt | Quelle |
|---|---|---|
| Datenpunkte | genau **104** | `dp_list.def` |
| `U64` auf dem Draht | **16-stelliger Hex-String**, kein Number (`Device_Serial_Number`, `Device_Build_Version`) | `datapoints.c:dp_value_to_json` |
| `U64` beim Schreiben | String, dezimal **oder** hex (`strtoull(...,0)`) | `datapoints.c:dp_value_from_json` |
| `ENUM` | JSON-Number, 1 Byte (`uint8_t`) | dito |
| `BOOL` | echtes JSON-Bool (kein 0/1) | dito |
| `STR` | max. **63** Zeichen + NUL (`DP_STR_MAX 64`); zu lang ⇒ `too_long` | `datapoints.h:82` |
| Lokale Slots | **`LOCAL_SERVER_MAX_CLIENTS = 1`** (frueher 2!) | `local_session.h:25` |
| Lokaler Frame RX | 4096 B; groesser ⇒ Forced Close | `local_buffer_pool.h:15` |
| Idle-Timeout | 300 s ohne **empfangenen** Frame | `local_server.h:25` |
| Heartbeat/Report lokal | `heartbeat_s = 0`, `report_s = 0` (aus) | `local_protocol.c:79` |
| `dp_read` mit `names=[]` | lokal nur `dp_report_full_noreset` ⇒ **nur 53 VOLATILE** | `local_protocol.c:44` |
| `dp_write_result` | `status`, `error`, `errors`, `warning=nvs_save_failed`, `network_save`, `readback` | `task_com.c:apply_dp_write` |
| Kommandos | `set_state{On,Off,Auto,Manual}`, `turn_on_duration(duration_steps)`, `restart`, `reboot`, `wd_fault`, `link_fault` | `command.c:command_protocol_map`, `task_com.c:103` |
| Duration-Schritt | **30 s** je `duration_steps` | `command.c:20` |
| `log_read` Body | `since_seq`, `min_level`, `max_records` (≤128), | `fp_session.c:228` |
| `log_batch` Body | `boot_id`, `first_seq_available`, `next_seq`, `dropped_count`, `overflow`, `records[{s,u,ev,mod,lvl,a[],t}]` | `task_com.c:264` |
| `log_read_prev` Body | `boot_id`, `available`, `records[]` (keine `next_seq`!) | dito |
| Log-Byte-Budget | 24 000 B normal / 4 000 B bei POOR link ⇒ Batch kann **gekuerzt** sein | dito |
| `hello` Felder | `device_id`, `protocol_version`, `fw_version`, `hw_rev`, `boot_reason`, `auth_schemes`, `auth_kids`, `client_nonce`; `serial` im Envelope | `fp_session.c:106` |
| Testgeraet | Serial `000001C0C01FA82A` ⇒ `device_id = esp32-a1b2c3d4e5f6`, kid `1` | `factory_config.c:24`, `devices.json` |

**Konsequenzen fuer die API**

1. `read_all()` sendet **104 explizite Namen** (nie `names=[]`).
   104 Namen ≈ 2,6 KB — passt in den 4096-B-Frame, aber knapp: der Poller muss
   `dp_read`-Requests nach Namenslaenge splitten (harte Grenze im Dispatcher).
2. `U64` braucht einen eigenen Codec (Hex-String ↔ `std::uint64_t`).
3. Nur **ein** lokaler Slot: Reconnect-Backoff und „slot busy" muessen als
   `ErrorDomain::RateLimit`/`Temporary` sauber unterscheidbar sein; parallele
   Clients gegen dasselbe Geraet sind nicht mehr moeglich.
4. Fountain-Keepalive ist Pflicht (WS-Ping zaehlt nicht als Aktivitaet).

---

## 1. Zielarchitektur

```
Anwendung (CLI / Qt / Backend)
        │
        ▼
  fountainer::Client                    ← libfountainer_client
   datapoints() polling() commands()
   logs() maintenance() events() raw()
        │
        ▼
  DatapointManager · DatapointPoller · Services
        │
        ▼
  ControllerSession · RequestDispatcher ← libfountainer_core
   handshake · HMAC · replay · Korrelation
        │
        ▼
  ITextTransport
   ├── BeastWssTransport   (PC → ESP,  Dialer)
   ├── AcceptedWssTransport(ESP → Backend, spaeter)
   └── FakeTransport       (Tests)
```

**Regel:** Transport, Protokoll, Datenpunktmodell und Anwendungs-API sind vier
getrennte Schichten. Kein Asio unterhalb von `Client`, kein JSON oberhalb von
`ControllerSession`.

### Verzeichnisse

```
include/fountainer/
  result.hpp error.hpp endpoint.hpp security.hpp
  client.hpp client_options.hpp connection.hpp events.hpp
  commands.hpp logs.hpp maintenance.hpp
  datapoints/{datapoint,generated,catalog,codec,snapshot,selection,
              write_set,manager,poller}.hpp
  protocol/{messages,canonical,auth,envelope,session,dispatcher,
            credential_provider,ota_policy}.hpp
  transport/{text_transport,wss_transport,tls_options,fake_transport}.hpp
  logging/logger.hpp
src/…            (spiegelbildlich)
tools/generate_datapoints.py + client_poll_policy.json
apps/fountainer-cli/
examples/{simple_client,polling_client,config_editor}.cpp
test/{unit,protocol,fake_device,hardware}/
```

CMake-Targets: `fountainer_core`, `fountainer_client` (beide `add_library`,
Alias `fountainer::…`), `fountainer-cli`, `unit_tests`, optional `examples`.

---

## 2. Arbeitspakete

| WP | Inhalt | Ergebnis |
|---|---|---|
| **WP1** | `Result<T>`/`Error`/`ErrorDomain`/`ErrorCode` | kein `null`-JSON mehr |
| **WP2** | `tools/generate_datapoints.py` → `datapoints/generated.hpp` aus `dp_list.def` + Poll-Policy-Overlay; Katalog, Schema-Hash, `DatapointId` | 104 typisierte Konstanten |
| **WP3** | `ITextTransport`, `BeastWssTransport` (aus `WssClient`), `FakeTransport`, `TlsOptions`/`EndpointIdentityPolicy`/`UnsafeTlsOptions` | Kern ohne Asio testbar |
| **WP4** | `ControllerSession` (aus `FountainSession`) + `RequestDispatcher` (per-Request-Deadline, erlaubte Antworttypen, Prioritaeten, Rate-Budget), `CredentialProvider`, `OtaPolicy`, `ConnectionInfo` | Protokollkern backend-faehig |
| **WP5** | Codec + `DatapointValue` + `DatapointSnapshot`/`CachedDatapoint` + `DatapointManager` (read/read_all/write/Batch/stage/commit/validate/cache/subscribe) | typisierte Domaenen-API |
| **WP6** | `DatapointPoller` (Klassen, Coalescing, Budget, driftfrei, Stats, OnConnect-Resync, Fountain-Keepalive) | ein Scheduler statt 104 Timer |
| **WP7** | `CommandService`, `LogService` (Auto-Pagination ueber „letzter empfangener Record"), `MaintenanceService`/`DiagnosticsService`, `EventBus` | Wire-Strings raus aus Anwendungscode |
| **WP8** | `Client`-Fassade: Lifecycle, eigener IO-Thread **oder** externer Executor, `ClientState`, Reconnect-Policy, Logger-Injektion, Metriken | `connect()` = Fountain `RUNNING` |
| **WP9** | `fountainer-cli` (info/read/write/dump/watch/logs/command/script) + 3 Beispiele; Docker-Kampagnen-Configs bleiben lauffaehig (`script`) | Testprogramm ist Anwendung der API, nicht die API |
| **WP10** | Tests: Unit (Codec/Katalog/Dispatcher/Poller mit Fake-Clock/Manager/Log-Pagination), Fake-Device-Integration, Hardware-Test (opt-in, Restore-Guard) | Gate fuer jeden weiteren Schritt |

Bestand, der **erhalten** bleibt: `canonical.*`, `auth.*` (Golden Vector!),
`envelope.*`, `fountain_messages.hpp` (erweitert um erlaubte Antworttypen),
`logging/logger.*`, `backoff.hpp`, `tls_context.*` (refaktoriert).

Bestand, der **ersetzt** wird: `application.*`, `config.*` (wird zur
Convenience-Schicht `ClientConfig::from_json_file`), `connection_manager.*`,
`protocol_handler.hpp`, `debug_protocol_handler.*`,
`fountain_protocol_handler.*`.

---

## 3. Zentrale Designentscheidungen

1. **`connect()` ist erst bei Fountain `RUNNING` erfolgreich.** TCP/TLS/WS
   allein reicht nicht — die Firmware akzeptiert `dp_write`/`command`/`log_*`
   erst im `running`-Zustand.
2. **Ein Fehlermodell, keine Exceptions im Normalbetrieb.** Remote-Rejection
   (`status="rejected"`) ist ein **Erfolg** auf Transportebene:
   `Result<WriteResult>` mit `applied() == false`.
3. **Typisiert zuerst, dynamisch daneben.** `dp::Fon_Current_Pressure` ist die
   Default-API; `read("Fon_Current_Pressure") → DatapointValue` bleibt fuer
   GUI/Tools erhalten.
4. **Compile-Time-Write-Schutz** ueber ein `WritableDatapoint`-Concept.
5. **Cache vs. Netzwerk sind sprachlich getrennt:** `read()` = Netz,
   `cached()` = lokal, `stage()`/`commit()` = Editor-Workflow.
6. **Ein Scheduler, gebuendelte Requests, Rate-Budget** (4 req/s steady, Burst 8
   von 5 req/s Firmware-Kapazitaet) und Prioritaeten — ein Pump-Off darf nie
   hinter der Polling-Queue stehen.
7. **Poll-Klassen sind Client-Policy**, nicht Firmware-Semantik → eigene
   Overlay-Datei `tools/client_poll_policy.json`, nicht `dp_list.def`.
8. **Generiert statt handgepflegt.** `generated.hpp` wird eingecheckt (kein
   Build-Zeit-Zugriff auf den Firmware-Baum), ein Test prueft die Aktualitaet
   gegen den Schema-Hash.

---

## 4. Reihenfolge / Gates

```
WP1 ─ WP2 ─┬─ WP3 ─ WP4 ─┬─ WP5 ─ WP6 ─┬─ WP8 ─ WP9
           │             └─ WP7 ───────┘
           └─ WP10 laeuft mit jedem WP mit
```

Gate je WP: `cmake --build` warnungsfrei + `ctest` gruen.
Gate WP8/WP9: E2E gegen das Produktivgeraet `000001C0C01FA82A`
(`esp32-a1b2c3d4e5f6`, aktuell 192.168.1.51) — Safe-Test-Matrix aus Konzept
§25.1, Restore-Guard, **kein** Firmware-Upgrade, **kein** `Network_Save
2/3/4`, **kein** `Log_Command 1/2`, **keine** Pumpen-Zustandskommandos ohne
ausdrueckliche Freigabe.

**Geraetestatus 16.08.:** Das USB-Devkit fnt-000001 (192.168.1.101) wird auf
Nutzeranweisung NICHT verwendet. Das Produktivgeraet ist cloud-online, aber
sein lokaler WSS-Server (Port 4443) ist derzeit AUS (Firmware ohne
local_server oder ohne Factory-TLS-Material). Bis dahin: Verifikation ueber
das Fake-Device (tools/fake_device.py, gleiche Protokollreferenz wie
fountainer_server); der Hardware-E2E folgt, sobald 4443 erreichbar ist.

---

## 5. API-Review (Senior-Durchsicht, 2. Iteration 16.08.)

Befunde der Durchsicht der ersten Umsetzung — alle in Iteration 2 behoben:

| # | Befund | Schwere | Massnahme |
|---|---|---|---|
| R1 | `connect()` blockierte ENDLOS, wenn der Client bereits `Ready` war (Completion wurde eingereiht, aber nie bedient); `Closing` ebenso | **Bug** | Ready ⇒ sofort mit aktueller `ConnectionInfo` antworten; Closing ⇒ `InvalidState` |
| R2 | Busy-Wait auf `io_thread_id` beim Client-Start las eine nicht-atomare `std::thread::id` (Data Race/UB) | **Bug** | `std::promise<std::thread::id>` |
| R3 | `Subscription`-Tokens (EventBus, DatapointManager) hielten rohe Zeiger auf Client-Interna — ein Token, das den Client ueberlebt, war Undefined Behavior trotz Doku | Robustheit | Innenleben als `shared_ptr`, Tokens halten `weak_ptr`; Abmelden nach Client-Tod ist jetzt ein No-op |
| R4 | `ClientOptions::default_request_timeout` war tote Konfiguration — `RequestSpec` hatte ein hartes 10-s-Default | API-Hygiene | `RequestSpec::timeout` ist `optional`; das Default kommt aus der Session-/Dispatcher-Konfiguration |
| R5 | Framegrenze 4096 als magische Zahl in `session.cpp` | Hygiene | `protocol::kMaxControlFrameBytes` (Wire-Vertrag gehoert in den Protokollkern) |
| R6 | `async_disconnect()` fehlte (Konzept §8.1); `disconnect()` kehrte zurueck, BEVOR die Verbindung wirklich zu war | API-Luecke | Disconnect-Waiter: sync wartet auf `Disconnected`, async liefert Completion |
| R7 | Builder-Variante fehlte (Konzept §8.3, immutable Konfiguration fuer Server-Code) | API-Luecke | `Client::builder(endpoint).with_tls(...).with_hmac(...).build()` -> `Result<Client>`; Client ist movable |
| R8 | Library-Logging hart auf stderr — Konzept §32 verlangt injizierbaren Logger | API-Luecke | `log::set_sink(...)` (Anwendung kann umleiten; Default bleibt stderr) |
| R9 | Der synchron-blockierende Wrapper (mutex+cv) war VIERMAL kopiert (Manager, Commands, Logs, RawProtocol) | Wartbarkeit | `detail::sync_wait<T>()` als eine Implementierung |
| R10 | `set_expected_device_id()` NACH `set_hmac()` band den Provider an die alte (leere) Identitaet — Reihenfolge-sensitiv | API-Falle | `FixedCredentialProvider` prueft keine Identitaet mehr; die Geraetepruefung macht ausschliesslich die Session (immer aktueller Wert) |
| R11 | Beispiel `config_editor` dereferenzierte ein `Result` ungeprueft | Vorbild-Funktion | Beispiel korrigiert |
| R12 | Manueller `connect()` waehrend des Reconnect-Backoffs startete den Versuch, liess aber den Timer weiterlaufen | Sauberkeit | Timer wird beim manuellen Connect storniert |

Nicht geaendert (bewusst): Callbacks laufen auf dem IO-Thread (Qt-Executor-
Adapter bleibt ein spaeteres Paket); 100-ms-Tick statt exakter
Timerprogrammierung (ausreichend fuer 250-ms-Realtime-Polling); Coalescing
prueft nur die Warteschlange, nicht In-Flight (der Poller verhindert
Aufstauen selbst).

---

## 6. Iteration 3: Hardware-E2E am Devkit + API-Ergaenzungen (16.08.)

Konzept-Durchgang Nr. 3 mit Fokus Umgaenglichkeit/Effizienz; Verifikation
diesmal am ECHTEN Geraet (USB-Devkit fnt-000001, fw 4.34.0, 192.168.1.101).

**Neue API-Bausteine (aus dem Konzept nachgezogen):**
- `DatapointRestoreGuard` (§25.4): Baseline sichern -> testen -> atomar
  restaurieren, auch im Fehlerpfad (RAII); `capture_all_writable()`.
- `datapoints/constraints.hpp` (§11.7): Cross-Field-Vorvalidierung als
  SPIEGEL von `dp_constraints_ok()` der Firmware (AlertLow < Min < Max <
  AlertHigh, MinOn/DryRun < MaxOn >= 10, ReportInterval 1..3600);
  eingehaengt in `validate_staged()` (staged + Cache-Fallback) und als
  `DatapointManager::validate_constraints(WriteSet)`.
- CLI-Verb `raw <type> [json]` als Diagnose-Escape-Hatch.
- `test/hardware/Test.cpp` (Target `hardware_test`): 73 Pruefungen ueber die
  Public API — Handshake/Info, read_all-Plausibilitaet aller 104 Punkte,
  Grenzwerte (26 Kandidaten atomar auf min UND max + Kettenextreme),
  Firmware-Negativtests, Atomizitaet, Staging, Commands, Logs inkl.
  Pagination, Polling/Subscriptions, typisierter Timeout, Restore.

**Am Geraet gefundene und behobene Client-Fehler:**
- Float/Double-Praezision: Client lehnte `Fon_Filter_Alpha = 0.01` (= min)
  ab, weil der Katalog double-Grenzen hielt, die Firmware aber float
  vergleicht -> Client vergleicht jetzt in float-Praezision.
- `LogService::read_all()`: 1 Retry pro Seite (Flash-Log-Pull kann haengen).

**Firmware-Befunde (fuer das Firmware-Team, NICHT clientseitig kaschierbar):**
1. Der lokale Server liefert WS-TX-Frames ueber ~10 KB NIE aus: `log_read`
   mit `max_records >= 110` (Antwort >= ~9,5 KB) bleibt kommentarlos ohne
   Antwort; 100 Records (9,4 KB) funktionieren. Das 24-KB-Byte-Budget von
   `task_com_fill_log_batch()` ist lokal unerreichbar. Workaround Client:
   read_all() paginiert mit 64 Records/Seite.
2. Lokales `dp_read` liefert KEINE `unknown`-Liste (`dp_read_into(...,
   NULL)` in local_protocol.c) — unbekannte Namen werden still weggelassen
   (Cloud-Pfad liefert die Liste). Konzept §3.5 ergaenzen.
3. `System_Uptime` & Co. aktualisieren nur im 5-s-Monitorzyklus
   (`main_monitor_cycle`) — schnelleres Polling dieser Punkte ist sinnlos;
   Poll-Klasse Status (5 s) ist das korrekte Minimum.

**Ergebnis:** hardware_test 73 PASS / 0 FAIL / 0 WARN / 2 SKIP (reboot- und
Log-Ack-Pfade bewusst ausgelassen); Baseline vollstaendig restauriert.
Unit: 93 Faelle / 817 Assertions (auch ASan/UBSan); Fake-Device-Integration
7/7 gruen.
