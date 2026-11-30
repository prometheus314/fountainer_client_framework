# fountainer_client_framework

C++23-Bibliothek für den Zugriff auf Fountainer-Geräte (ESP32-S3) über den
lokalen Wartungsport: WSS mit mTLS auf Port 4443, HMAC-Handshake, typsichere
Datenpunkte, Kommandos, Logs und Geräteereignisse. Dazu gehören das
Kommandozeilenwerkzeug `fountainer-cli` und Beispiele.

## Voraussetzungen

- Linux, GCC ≥ 14 (C++23), CMake ≥ 3.20, Ninja
- Boost (System, Asio, Beast), OpenSSL ≥ 3, nlohmann-json 3, Catch2 v3 (nur Tests)

```bash
sudo apt install g++ cmake ninja-build libboost-system-dev libssl-dev \
                 nlohmann-json3-dev catch2
```

## Bauen

```bash
bash build.sh               # Debug-Build, Unit-Tests laufen mit
bash build.sh --release     # Release-Build
bash build.sh --no-tests    # nur kompilieren
```

`build.sh` baut außerhalb des Quellbaums nach
`~/.cache/fountainer_build/client_framework` (anderes Ziel:
`FOUNTAINER_BUILD_DIR=/pfad`). Ohne Skript:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Ergebnis: `libfountainer_core.a`, `libfountainer_client.a`, `fountainer-cli`
und die Beispiele `example_*`.

## Installieren

```bash
sudo cmake --install build                        # nach /usr/local
cmake --install build --prefix "$HOME/.local"     # ohne root
```

Installiert werden die beiden Bibliotheken, die Header (`include/fountainer/`),
`fountainer-cli` und das CMake-Paket `fountainer`.

## Im eigenen Projekt verwenden

Nach der Installation (bei eigenem Präfix `-DCMAKE_PREFIX_PATH=<präfix>`):

```cmake
find_package(fountainer REQUIRED)
target_link_libraries(my_app PRIVATE fountainer::client)
```

Oder ohne Installation als Unterverzeichnis:

```cmake
add_subdirectory(fountainer_client_framework fountainer EXCLUDE_FROM_ALL)
target_link_libraries(my_app PRIVATE fountainer::client)
```

## Kurzanleitung

Für eine Verbindung braucht man die IP des Geräts, das CA-Zertifikat, ein
Client-Zertifikat mit Schlüssel und den HMAC-Schlüssel des Geräts.
Zertifikate und Schlüssel gehören nie ins Repository (siehe `certs/README.md`).

```cpp
#include <iostream>
#include <thread>
#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

int main()
{
    // 1. Client bauen: Adresse, TLS-Dateien, HMAC-Schlüssel.
    auto built = Client::builder(Endpoint{"192.0.2.10"})   // Port 4443, /ws
        .with_tls(TlsCredentials::mutual_tls("ca.pem", "client.crt", "client.key",
            EndpointIdentityPolicy::VerifyCertificateChainOnly))
        .with_hmac(*HmacCredentials::from_file("1", "device.hmac"))
        .build();
    if (!built) { std::cerr << built.error().to_string() << '\n'; return 1; }
    Client client = std::move(*built);

    // 2. Verbinden: Erfolg heißt, das Gerät ist angemeldet und bereit.
    auto info = client.connect();
    if (!info) { std::cerr << info.error().to_string() << '\n'; return 1; }
    std::cout << info->device_id << " fw " << info->firmware_version << '\n';

    // 3. Lesen: typisiert, hier Result<float>.
    if (auto p = client.datapoints().read(dp::Fon_Current_Pressure))
        std::cout << "Druck: " << *p << " bar\n";

    // 4. Schreiben: eine Ablehnung des Geräts ist ein Ergebnis, kein Fehler.
    auto written = client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
    if (written && !written->applied()) std::cerr << "abgelehnt\n";

    // 5. Regelmäßig abfragen und auf Änderungen reagieren.
    auto subscription = client.datapoints().subscribe(
        dp::Fon_Current_Pressure,
        [](const DatapointChange<float>& change) {
            std::cout << change.value << " bar\n";
        });
    client.polling().every(1s, dp::Fon_Current_Pressure);
    client.polling().start();
    std::this_thread::sleep_for(10s);

    // 6. Trennen.
    (void)client.disconnect();
}
```

Das Wichtigste:

- Jeder Aufruf liefert `Result<T>`: entweder den Wert oder einen `Error` mit
  `to_string()`. Es werden keine Exceptions geworfen.
- `read()` fragt das Gerät, `cached()` liefert den zuletzt bekannten Wert.
- Ein Schreibzugriff auf einen Nur-Lese-Datenpunkt übersetzt nicht.
- Alle Datenpunkte stehen typisiert unter `dp::<Name>` bereit.
- Weitere Dienste: `client.commands()`, `client.logs()`,
  `client.maintenance()`, `client.events()`.
- Das Gerät erlaubt nur einen lokalen Client gleichzeitig.

Vollständige Programme stehen in `examples/`.

## Kommandozeile

`fountainer-cli` liest die Verbindungsdaten aus einer JSON-Datei (Vorlage:
`config/client.json`):

```bash
fountainer-cli config/client.json info
fountainer-cli config/client.json read Fon_Current_Pressure System_Uptime
fountainer-cli config/client.json read-all
fountainer-cli config/client.json write Fon_Event_Label=7
fountainer-cli config/client.json watch 1000 Fon_Current_Pressure
fountainer-cli config/client.json logs
fountainer-cli config/client.json command set_state Off
```

## Tests

Die Unit-Tests brauchen weder Netz noch Gerät und laufen bei jedem Build mit.
Von Hand: `ctest --test-dir <build> --output-on-failure`. Der Test gegen ein
echtes Testgerät läuft nie automatisch: `bash build.sh --hw <config.json>`.

Architektur, Testdetails und Erweiterungshinweise: `docs/entwicklung.md`.

## Lizenz

Apache License 2.0, siehe [LICENSE](LICENSE) und [NOTICE](NOTICE). Die
Software wird ohne Gewährleistung bereitgestellt.
