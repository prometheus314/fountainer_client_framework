#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Entrypoint of the client container: configures and builds from the mounted
# source code (/app) into the named volume /app/build and then runs the
# requested command. The unit tests run on every build
# (FOUNTAINER_RUN_TESTS_ON_BUILD, default ON).
#
#   build             -> compile (incl. unit tests)
#   test              -> compile (incl. unit tests), then ctest again
#   run [args...]     -> compile + start fountainer-cli
#   runonly [args...] -> start ONLY (no build) — for multi-client: `build`
#                        once, then N containers with `runonly` (no
#                        parallel build races on the fcf_build volume).
#
# CLI invocation: fountainer-cli $CLIENT_CONFIG <args>; without arguments
# `watch` is started (default polling, runs until SIGINT — corresponds to the
# former continuous operation of the application). The campaign configs with
# fountain.sequence run with `script`.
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
        # exec: the CLI becomes PID 1 and receives SIGINT/SIGTERM directly
        exec /app/build/fountainer-cli \
            "${CLIENT_CONFIG:-/app/config/client.json}" "$@"
        ;;
    *)
        echo "unknown command: ${cmd} (expected build|test|run|runonly)" >&2
        exit 2
        ;;
esac
