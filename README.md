# fountainer_client_framework

> AI-assisted project: code, tests and documentation were developed with the help of AI tools.

[![CI](https://github.com/prometheus314/fountainer_client_framework/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/prometheus314/fountainer_client_framework/actions/workflows/ci.yml)

C++23 library for accessing Fountainer devices (ESP32-S3) through the local
maintenance port: WSS with mTLS on port 4443, HMAC handshake, type-safe
datapoints, commands, logs and device events. It comes with the command-line
tool `fountainer-cli` and examples.

## Requirements

- Linux, GCC ≥ 14 (C++23), CMake ≥ 3.20, Ninja
- Boost (System, Asio, Beast), OpenSSL ≥ 3, nlohmann-json 3, Catch2 v3 (tests only)

```bash
sudo apt install g++ cmake ninja-build libboost-system-dev libssl-dev \
                 nlohmann-json3-dev catch2
```

## Building

```bash
bash build.sh               # debug build, runs the unit tests
bash build.sh --release     # release build
bash build.sh --no-tests    # compile only
```

`build.sh` builds out of tree into
`~/.cache/fountainer_build/client_framework` (different target:
`FOUNTAINER_BUILD_DIR=/path`). Without the script:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Result: `libfountainer_core.a`, `libfountainer_client.a`, `fountainer-cli`
and the examples `example_*`.

## Installing

```bash
sudo cmake --install build                        # to /usr/local
cmake --install build --prefix "$HOME/.local"     # without root
```

This installs the two libraries, the headers (`include/fountainer/`),
`fountainer-cli` and the CMake package `fountainer`.

## Using it in your own project

After installation (with a custom prefix: `-DCMAKE_PREFIX_PATH=<prefix>`):

```cmake
find_package(fountainer REQUIRED)
target_link_libraries(my_app PRIVATE fountainer::client)
```

Or without installation, as a subdirectory:

```cmake
add_subdirectory(fountainer_client_framework fountainer EXCLUDE_FROM_ALL)
target_link_libraries(my_app PRIVATE fountainer::client)
```

## Quick start

A connection needs the device's IP address, the CA certificate, a client
certificate with its key and the device's HMAC key. Certificates and keys
never belong in the repository (see `certs/README.md`).

```cpp
#include <iostream>
#include <thread>
#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

using namespace fountainer;
using namespace std::chrono_literals;

int main()
{
    // 1. Build the client: address, TLS files, HMAC key.
    auto built = Client::builder(Endpoint{"192.0.2.10"})   // port 4443, /ws
        .with_tls(TlsCredentials::mutual_tls("ca.pem", "client.crt", "client.key",
            EndpointIdentityPolicy::VerifyCertificateChainOnly))
        .with_hmac(*HmacCredentials::from_file("1", "device.hmac"))
        .build();
    if (!built) { std::cerr << built.error().to_string() << '\n'; return 1; }
    Client client = std::move(*built);

    // 2. Connect: success means the device is authenticated and ready.
    auto info = client.connect();
    if (!info) { std::cerr << info.error().to_string() << '\n'; return 1; }
    std::cout << info->device_id << " fw " << info->firmware_version << '\n';

    // 3. Read: typed, here Result<float>.
    if (auto p = client.datapoints().read(dp::Fon_Current_Pressure))
        std::cout << "pressure: " << *p << " bar\n";

    // 4. Write: a rejection by the device is a result, not an error.
    auto written = client.datapoints().write(dp::Fon_Event_Label, std::uint8_t{7});
    if (written && !written->applied()) std::cerr << "rejected\n";

    // 5. Poll regularly and react to changes.
    auto subscription = client.datapoints().subscribe(
        dp::Fon_Current_Pressure,
        [](const DatapointChange<float>& change) {
            std::cout << change.value << " bar\n";
        });
    client.polling().every(1s, dp::Fon_Current_Pressure);
    client.polling().start();
    std::this_thread::sleep_for(10s);

    // 6. Disconnect.
    (void)client.disconnect();
}
```

The essentials:

- Every call returns `Result<T>`: either the value or an `Error` with
  `to_string()`. No exceptions are thrown.
- `read()` queries the device, `cached()` returns the last known value.
- Writing to a read-only datapoint does not compile.
- All datapoints are available, typed, as `dp::<Name>`.
- Further services: `client.commands()`, `client.logs()`,
  `client.maintenance()`, `client.events()`.
- The device allows only one local client at a time.

Complete programs are in `examples/`.

## Command line

`fountainer-cli` reads the connection settings from a JSON file (template:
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

The unit tests need neither network nor device and run with every build.
By hand: `ctest --test-dir <build> --output-on-failure`. The test against a
real test device never runs automatically: `bash build.sh --hw <config.json>`.

Architecture, test details and extension notes: `docs/development.md`.

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). The
software is provided without warranty.
