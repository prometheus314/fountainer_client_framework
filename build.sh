#!/usr/bin/env bash
# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# Baut das fountainer_client_framework und fuehrt danach IMMER die Unit-Tests
# aus (Arbeitspaket 07.11.26, Aufgabe 1). Aufruf:
#
#     bash build.sh [--release] [--asan] [--clean] [--no-tests]
#                   [--hw <client-config.json>] [--docker]
#
#   --release   CMAKE_BUILD_TYPE=Release (Default: Debug)
#   --asan      zusaetzlicher Build mit AddressSanitizer/UBSan in eigenem
#               Build-Verzeichnis, Tests laufen darunter noch einmal
#   --clean     Build-Verzeichnis vorher loeschen
#   --no-tests  nur kompilieren (fuer CI-Stufen, die Tests separat fahren)
#   --hw CFG    danach test/hardware/Test.cpp gegen ein ECHTES Geraet
#               (nie gegen die Produktionspumpe — s. SESSION.md)
#   --docker    stattdessen im Container bauen/testen (docker compose)
#
# Das Build-Verzeichnis liegt NICHT im Quellbaum: der SHARE ist ein
# CIFS-Mount ohne Exec-Bit, dort laesst sich kein Binary starten.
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
        -h|--help)  sed -n '3,22p' "$0"; exit 0 ;;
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

configure_and_build() {   # <dir> <extra cmake args...>
    local dir="$1"; shift
    [ "${CLEAN}" = 1 ] && rm -rf "${dir}"
    local gen=()
    command -v ninja >/dev/null 2>&1 && gen=(-G Ninja)
    cmake -S "${SRC}" -B "${dir}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" "${gen[@]}" "$@" >/dev/null
    cmake --build "${dir}" -j"$(nproc)"
}

run_tests() {   # <dir>
    ctest --test-dir "$1" --output-on-failure
}

step "Build (${BUILD_TYPE}) -> ${BUILD}"
configure_and_build "${BUILD}"

if [ "${TESTS}" = 1 ]; then
    step "Unit-Tests"
    run_tests "${BUILD}"
fi

if [ "${ASAN}" = 1 ]; then
    SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
    step "Build mit ASan/UBSan -> ${BUILD}-asan"
    configure_and_build "${BUILD}-asan" \
        -DCMAKE_CXX_FLAGS="${SAN_FLAGS}" -DCMAKE_EXE_LINKER_FLAGS="${SAN_FLAGS}"
    if [ "${TESTS}" = 1 ]; then
        step "Unit-Tests unter ASan/UBSan"
        ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
            run_tests "${BUILD}-asan"
    fi
fi

if [ -n "${HW_CONFIG}" ]; then
    step "Hardware-Test gegen $(basename "${HW_CONFIG}")"
    if grep -q '"192.168.1.51"\|esp32-a1b2c3d4e5f6' "${HW_CONFIG}"; then
        echo "ABBRUCH: ${HW_CONFIG} zeigt auf die Produktionspumpe." >&2
        exit 3
    fi
    "${BUILD}/test/hardware_test" "${HW_CONFIG}"
fi

echo
echo "build.sh: OK (${BUILD})"
