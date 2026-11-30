#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Build script: builds the fountainer_client_framework out-of-tree; the
# unit tests run as part of the build (CMake option
# FOUNTAINER_RUN_TESTS_ON_BUILD). Usage:
#
#     bash build.sh [--release] [--asan] [--clean] [--no-tests]
#                   [--hw <client-config.json>] [--docker]
#
#   --release   CMAKE_BUILD_TYPE=Release (default: Debug)
#   --asan      additional build with AddressSanitizer/UBSan in its own
#               build directory; the tests run again under it
#   --clean     delete the build directory first
#   --no-tests  compile only (FOUNTAINER_RUN_TESTS_ON_BUILD=OFF)
#   --hw CFG    afterwards test/hardware/hardware_test.cpp against a REAL device
#               (test/development devices only, never a production device)
#   --docker    build/test in the container instead (docker compose)
#
# The build directory is NOT inside the source tree (the source tree may be
# on a noexec mount, where no binary could be started).
#   FOUNTAINER_BUILD_DIR   base directory (default ~/.cache/fountainer_build)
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
        --hw)       shift; HW_CONFIG="${1:?--hw needs a client config}" ;;
        --docker)   DOCKER=1 ;;
        -h|--help)  sed -n '6,24p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

if [ "${DOCKER}" = 1 ]; then
    docker compose build
    if [ "${TESTS}" = 1 ]; then docker compose run --rm client test; else docker compose run --rm client build; fi
    exit 0
fi

step() { echo; echo "== $* =="; }

# Configure + build; the unit tests run within the build step
# (target fountainer_run_tests), a red test aborts the build.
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

step "Build (${BUILD_TYPE}) + unit tests -> ${BUILD}"
configure_and_build "${BUILD}"

if [ "${ASAN}" = 1 ]; then
    SAN_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
    step "Build with ASan/UBSan + unit tests -> ${BUILD}-asan"
    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
        configure_and_build "${BUILD}-asan" \
        -DCMAKE_CXX_FLAGS="${SAN_FLAGS}" -DCMAKE_EXE_LINKER_FLAGS="${SAN_FLAGS}"
fi

if [ -n "${HW_CONFIG}" ]; then
    step "Hardware test against $(basename "${HW_CONFIG}")"
    # Deny list: configurations of production devices are never tested.
    # FOUNTAINER_HW_DENY = space-separated patterns (host/IP/device ID).
    for deny in ${FOUNTAINER_HW_DENY:-192.168.1.51 esp32-a1b2c3d4e5f6}; do
        if grep -qF "${deny}" "${HW_CONFIG}"; then
            echo "ABORT: ${HW_CONFIG} contains blocked target '${deny}'." >&2
            exit 3
        fi
    done
    "${BUILD}/test/hardware_test" "${HW_CONFIG}"
fi

echo
echo "build.sh: OK (${BUILD})"
