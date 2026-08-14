#!/usr/bin/env bash
# Entrypoint des Client-Containers: konfiguriert und baut aus dem gemounteten
# Quellcode (/app) in das Named Volume /app/build und fuehrt dann das
# gewuenschte Kommando aus.
#
#   build  -> nur kompilieren
#   test   -> kompilieren + Unit-Tests (ctest)
#   run    -> kompilieren + Client starten (Config aus $CLIENT_CONFIG)
set -euo pipefail

cmd="${1:-run}"
build_type="${BUILD_TYPE:-Debug}"

cmake -S /app -B /app/build -DCMAKE_BUILD_TYPE="${build_type}" >/dev/null
cmake --build /app/build -j"$(nproc)"

case "${cmd}" in
    build)
        ;;
    test)
        ctest --test-dir /app/build --output-on-failure
        ;;
    run)
        # exec: der Client wird PID 1 und erhaelt SIGINT/SIGTERM direkt
        exec /app/build/fountainer_client "${CLIENT_CONFIG:-/app/config/client.docker.json}"
        ;;
    *)
        echo "unknown command: ${cmd} (expected build|test|run)" >&2
        exit 2
        ;;
esac
