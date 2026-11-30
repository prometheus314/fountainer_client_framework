#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Entrypoint des Client-Containers: konfiguriert und baut aus dem gemounteten
# Quellcode (/app) in das Named Volume /app/build und fuehrt dann das
# gewuenschte Kommando aus. Die Unit-Tests laufen bei jedem Build mit
# (FOUNTAINER_RUN_TESTS_ON_BUILD, Default ON).
#
#   build             -> kompilieren (inkl. Unit-Tests)
#   test              -> kompilieren (inkl. Unit-Tests), dann ctest erneut
#   run [args...]     -> kompilieren + fountainer-cli starten
#   runonly [args...] -> NUR starten (kein Build) — fuer Multi-Client: einmal
#                        `build`, dann N Container mit `runonly` (keine
#                        parallelen Build-Races auf dem fcf_build-Volume).
#
# CLI-Aufruf: fountainer-cli $CLIENT_CONFIG <args>; ohne Argumente wird
# `watch` gestartet (Default-Polling, laeuft bis SIGINT — entspricht dem
# frueheren Dauerbetrieb der Application). Die Kampagnen-Configs mit
# fountain.sequence laufen mit `script`.
set -euo pipefail

cmd="${1:-run}"
build_type="${BUILD_TYPE:-Debug}"

if [ "${cmd}" != "runonly" ]; then
    cmake -S /app -B /app/build -DCMAKE_BUILD_TYPE="${build_type}" >/dev/null
    cmake --build /app/build -j"$(nproc)"
fi

case "${cmd}" in
    build)
        ;;
    test)
        ctest --test-dir /app/build --output-on-failure
        ;;
    run|runonly)
        shift || true
        if [ "$#" -eq 0 ]; then
            set -- watch
        fi
        # exec: die CLI wird PID 1 und erhaelt SIGINT/SIGTERM direkt
        exec /app/build/fountainer-cli \
            "${CLIENT_CONFIG:-/app/config/client.json}" "$@"
        ;;
    *)
        echo "unknown command: ${cmd} (expected build|test|run|runonly)" >&2
        exit 2
        ;;
esac
