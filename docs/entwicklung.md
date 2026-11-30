# Entwicklerhinweise

Ergänzung zur `README.md`: Architektur, Tests im Detail und typische
Erweiterungen.

## Architektur

![Systemkontext](architecture/images/Systemkontext.svg)

*Abbildung 1 – Systemkontext: Ein Anwender oder Programm nutzt eine
Framework-basierte Anwendung, die über den lokalen Wartungsport (WSS + mTLS)
mit dem Fountainer-Gerät spricht. Der Fountainer-Server ist im Normalbetrieb
die Gegenstelle des Geräts und liefert die Protokollreferenz.*

![Container](architecture/images/Container.svg)

*Abbildung 2 – Container: Die Bibliothek ist der Kern; `fountainer-cli` und
die Beispiele bauen auf ihrer Public API auf. Die Python-Werkzeuge erzeugen
den Datenpunktkatalog und emulieren das Gerät für Integrationstests.*

![Komponenten](architecture/images/Komponenten.svg)

*Abbildung 3 – Komponenten der Bibliothek: Die Client-Fassade verdrahtet
Dienste, Datenpunkte, Protokoll-Session und Transport. Protokoll und
Datenpunkte kennen keine Sockets (`fountainer_core`), nur der Transport nutzt
Boost.Beast/OpenSSL (`fountainer_client`).*

Quelle der Diagramme ist `architecture/workspace.dsl` (Structurizr DSL).
Neu rendern: mit der Structurizr CLI nach Mermaid exportieren
(`export -w workspace.dsl -f mermaid`) und die `.mmd`-Dateien z. B. mit
`@mermaid-js/mermaid-cli` (`mmdc`) nach SVG umwandeln.

## Tests

- **Unit-Tests** (`test/`, Catch2, 247 Testfälle): ohne Netz und ohne Gerät.
  Der komplette Client läuft dabei über `test/support/fake_transport.hpp`
  (`FakeDevice` spielt die Geräteseite inkl. HMAC-Proof); der WSS-Transport
  wird gegen einen In-Process-Server mit zur Laufzeit erzeugten Zertifikaten
  getestet. Jede öffentliche Funktion hat mindestens einen Test.
- **Katalog-Drift-Test**: vergleicht `generated.hpp` mit der `dp_list.def`
  der Firmware, wenn `../fountainer_firmware` daneben liegt
  (oder `-DFOUNTAINER_DP_LIST_DEF=<pfad>`); sonst übersprungen.
- **Integrationstest** `bash tools/integration_test.sh`: CLI im Container
  gegen `tools/fake_device.py`.
- **Hardware-Test** `test/hardware/hardware_test.cpp` (Target `hardware_test`):
  Safe-Matrix gegen ein echtes Testgerät, nie automatisch;
  `bash build.sh --hw config/<testgeraet>.json`.
  Ist die Firmware älter als der Katalog, das Programm direkt mit
  `--allow-missing` starten: fehlende Datenpunkte sind dann nur Warnungen.

Die Unit-Tests laufen **bei jedem Build automatisch** – auch bei einem
reinen `cmake --build`: das Target `fountainer_run_tests` hängt am ALL-Target,
startet nach dem Linken `ctest` und lässt den Build bei einem roten Test
scheitern. Abschalten mit `-DFOUNTAINER_RUN_TESTS_ON_BUILD=OFF` (bzw.
`build.sh --no-tests`); von Hand: `ctest --test-dir <build> --output-on-failure`.

## Orientierung im Framework

| Pfad | Inhalt |
|---|---|
| `include/fountainer/` | Public API: `client.hpp` (Einstieg), `result.hpp`, `error.hpp`, `security.hpp`, `commands.hpp`, `logs.hpp`, `maintenance.hpp`, `events.hpp` |
| `include/fountainer/datapoints/` | Katalog (`generated.hpp`, generiert), Codec, Manager, Poller, Constraints, RestoreGuard |
| `include/fountainer/protocol/` | Session, Dispatcher, HMAC-Auth, Envelope, Nachrichtentabelle |
| `include/fountainer/transport/` | Transport-Abstraktion und WSS-Implementierung |
| `src/` | Implementierungen (gleiche Struktur) |
| `apps/fountainer-cli/`, `examples/` | Programme auf der Public API |
| `test/`, `test/support/`, `test/hardware/` | Unit-Tests, Fake-Transport, Hardware-Test |
| `tools/` | Katalog-Generator, Poll-Policy, Fake-Device, Integrations-/Fuzz-Tests |
| `config/`, `certs/`, `docker/` | Beispielkonfigurationen, Zertifikatshinweise, Container-Entrypoint |
| `docs/` | Architekturdiagramme, API-Konzept |

Einstiegspunkte: `Client` und `Client::Builder` in `client.hpp`; die Dienste
erreicht man über `client.datapoints()`, `polling()`, `commands()`, `logs()`,
`maintenance()`, `events()` und `raw()`.

Typische Aufgaben:

- **Neuer Datenpunkt**: In der Firmware `dp_list.def` ergänzen, dann
  `python3 tools/generate_datapoints.py` (Prüfung: `--check`). Die
  Poll-Klasse (Realtime/Status/Config/OnConnect/Disabled) steht in
  `tools/client_poll_policy.json`; die Zähltests in `test/test_catalog.cpp`
  anpassen. Danach steht `dp::<Name>` typisiert bereit.
- **Neues Kommando**: Nachricht ggf. in `protocol/fountain_messages.hpp`
  eintragen, typisierte Methode in `CommandService` (`commands.hpp/.cpp`)
  über `async_raw()` ergänzen, Test in `test/` hinzufügen.
- **Neue Cross-Field-Regel**: `datapoints/constraints.cpp` (Spiegel von
  `dp_constraints_ok()` der Firmware) plus Test in `test_constraints.cpp`.
- **Neues Geräteereignis**: Typ in `events.hpp`, Parsing in
  `protocol/session.cpp`, Weitergabe in `client.cpp`.
- **Anderer Transport** (Backend, Tests): `ITransportDialer`/`ITextTransport`
  implementieren und per `with_transport_factory()` einsetzen.

Verbindliche Firmware-Eckdaten: nur Text-Frames, ein Client gleichzeitig,
gesendete Frames höchstens 4096 Byte, höchstens 5 Frames/s (der Dispatcher
bleibt mit 4/s darunter), Idle-Timeout 300 s ohne empfangenen Frame (der
Poller sendet nach 240 s Stille einen Keepalive), `read_all()` fragt immer
alle Namen explizit ab. Hintergrund: `design/api_concept_client.md`.
