#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Build-Skript: baut das fountainer_client_framework out-of-tree; die
# Unit-Tests laufen dabei als Teil des Builds (CMake-Option
# FOUNTAINER_RUN_TESTS_ON_BUILD). Aufruf:
#
#     bash build.sh [--release] [--asan] [--clean] [--no-tests]
#                   [--hw <client-config.json>] [--docker]
#
#   --release   CMAKE_BUILD_TYPE=Release (Default: Debug)
#   --asan      zusaetzlicher Build mit AddressSanitizer/UBSan in eigenem
#               Build-Verzeichnis, Tests laufen darunter noch einmal
#   --clean     Build-Verzeichnis vorher loeschen
#   --no-tests  nur kompilieren (FOUNTAINER_RUN_TESTS_ON_BUILD=OFF)
#   --hw CFG    danach test/hardware/hardware_test.cpp gegen ein ECHTES Geraet
#               (nur Test-/Entwicklungsgeraete, nie ein Produktivgeraet)
#   --docker    stattdessen im Container bauen/testen (docker compose)
#
# Das Build-Verzeichnis liegt NICHT im Quellbaum (der Quellbaum darf auf
# einem noexec-Mount liegen, dort liesse sich kein Binary starten).
#   FOUNTAINER_BUILD_DIR   Basisverzeichnis (Default ~/.cache/fountainer_build)
set -euo pipefail

cd "$(dirname "$0")"
SRC="$(pwd)"
BASE="${FOUNTAINER_BUILD_DIR:-${HOME}/.cache/fountainer_build}"
BUILD="${BASE}/client_framework"
BUILD_TYPE=Debug
ASAN=0
CLEAN=0
TESTS=1
HW_CONFIG=""
DOCKER=0

while [ $# -gt 0 ]; do
    case "$1" in
        --release)  BUILD_TYPE=Release ;;
        --asan)     ASAN=1 ;;
        --clean)    CLEAN=1 ;;
        --no-tests) TESTS=0 ;;
        --hw)       shift; HW_CONFIG="${1:?--hw braucht eine Client-Config}" ;;
        --docker)   DOCKER=1 ;;
        -h|--help)  sed -n '6,24p' "$0"; exit 0 ;;
        *) echo "unbekannte Option: $1" >&2; exit 2 ;;
    esac
    shift
done

if [ "${DOCKER}" = 1 ]; then
    docker compose build
    if [ "${TESTS}" = 1 ]; then docker compose run --rm client test; else docker compose run --rm client build; fi
    exit 0
fi

step() { echo; echo "== $* =="; }

# Konfigurieren + bauen; die Unit-Tests laufen im Build-Schritt mit
# (Target fountainer_run_tests), ein roter Test bricht den Build ab.
configure_and_build() {   # <dir> <extra cmake args...>
    local dir="$1"; shift
    [ "${CLEAN}" = 1 ] && rm -rf "${dir}"
    local gen=()
    command -v ninja >/dev/null 2>&1 && gen=(-G Ninja)
    local run_tests=OFF
    [ "${TESTS}" = 1 ] && run_tests=ON
    cmake -S "${SRC}" -B "${dir}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DFOUNTAINER_RUN_TESTS_ON_BUILD="${run_tests}" "${gen[@]}" "$@" >/dev/null
    cmake --build "${dir}" -j"$(nproc)"
}

step "Build (${BUILD_TYPE}) + Unit-Tests -> ${BUILD}"
configure_and_build "${BUILD}"

if [ "${ASAN}" = 1 ]; then
    SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
    step "Build mit ASan/UBSan + Unit-Tests -> ${BUILD}-asan"
    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
        configure_and_build "${BUILD}-asan" \
        -DCMAKE_CXX_FLAGS="${SAN_FLAGS}" -DCMAKE_EXE_LINKER_FLAGS="${SAN_FLAGS}"
fi

if [ -n "${HW_CONFIG}" ]; then
    step "Hardware-Test gegen $(basename "${HW_CONFIG}")"
    # Sperrliste: Konfigurationen von Produktivgeraeten werden nie getestet.
    # FOUNTAINER_HW_DENY = Leerzeichen-getrennte Muster (Host/IP/Device-ID).
    for deny in ${FOUNTAINER_HW_DENY:-192.168.1.51 esp32-a1b2c3d4e5f6}; do
        if grep -qF "${deny}" "${HW_CONFIG}"; then
            echo "ABBRUCH: ${HW_CONFIG} enthaelt gesperrtes Ziel '${deny}'." >&2
            exit 3
        fi
    done
    "${BUILD}/test/hardware_test" "${HW_CONFIG}"
fi

echo
echo "build.sh: OK (${BUILD})"
