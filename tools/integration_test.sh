#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Integration test of the framework against the fake device
# (tools/fake_device.py, device role with fountain_proto as the protocol
# reference). Runs on the host (needs docker compose + python3-websockets):
#     bash tools/integration_test.sh
#
# Scenarios:
#   1. Unit tests in the container
#   2. connect() == Fountain RUNNING; info returns the device identity
#   3. read-all (all catalog names explicitly)
#   4. write + readback, remote rejection as a result
#   5. Log pull with pagination (shortened batches)
#   6. command set_state
#   7. Reconnect after a server restart
set -euo pipefail

cd "$(dirname "$0")/.."

# Testbed PKI for the fake device, its port and the client configuration
# (path inside the container) that points to the fake device.
CA="../DO_NOT_COMMIT/CA/root/certs/ca.crt.pem"
CERT="../DO_NOT_COMMIT/CA/server/server.crt.pem"
KEY="../DO_NOT_COMMIT/CA/server/server.key.pem"
KEY_PW="${TLS_KEY_PASSWORD:-change-me}"
PORT=4444
CFG=/app/config/client.fake.json

# fail: message to stderr, clean up, exit the script with 1.
# ok: report a passed scenario.
fail() { echo "FAIL: $*" >&2; cleanup; exit 1; }
ok()   { echo "OK:   $*"; }

# PID of the running fake device; empty = none started.
FAKE_PID=""
# Stops the fake device (if started) and removes the watch container from
# scenario 7. Also runs on every script exit (trap) and may be called
# multiple times.
cleanup() {
    [ -n "${FAKE_PID}" ] && kill "${FAKE_PID}" 2>/dev/null || true
    docker rm -f fcf_it_watch >/dev/null 2>&1 || true
}
trap cleanup EXIT

# Starts the fake device in the background (with --push, output to
# /tmp/fake_device.log), stores the PID and aborts if the process is no
# longer alive after 2 s.
start_fake() {
    python3 tools/fake_device.py --port "${PORT}" --ca "${CA}" --cert "${CERT}" \
        --key "${KEY}" --key-password "${KEY_PW}" --push \
        > /tmp/fake_device.log 2>&1 &
    FAKE_PID=$!
    sleep 2
    kill -0 "${FAKE_PID}" || fail "fake_device does not start (see /tmp/fake_device.log)"
}

# Calls the CLI once in the container with the fake configuration;
# stdout and stderr end up together in the output.
cli() {
    CLIENT_CONFIG="${CFG}" docker compose run --rm client runonly "$@" 2>&1
}

echo "== Build =="
docker compose build >/dev/null
docker compose run --rm client build >/dev/null || fail "Build"

echo "== 1. Unit tests =="
docker compose run --rm client test >/dev/null || fail "unit tests"
ok "unit tests"

start_fake

echo "== 2. connect/info =="
out="$(cli info)" || fail "info"
echo "${out}" | grep -q "device_id: esp32-fake01" || fail "info: identity missing"
echo "${out}" | grep -q "session established" || fail "info: no Fountain RUNNING"
ok "connect() == RUNNING, ConnectionInfo complete"

echo "== 3. read-all =="
out="$(cli read-all)" || fail "read-all"
echo "${out}" | grep -q "^139 datapoints" || fail "read-all: not 139 datapoints"
ok "read-all returns all 139 datapoints"

echo "== 4. write =="
out="$(cli write Fon_Min_Pressure=2.2)" || fail "write"
echo "${out}" | grep -q "applied" || fail "write: not applied"
echo "${out}" | grep -q "Fon_Min_Pressure = 2.20 bar" || fail "write: readback missing"
out="$(cli write Fon_Event_Label=99 || true)"
echo "${out}" | grep -q "out_of_range" || fail "write: out_of_range not detected"
ok "write with readback + validation"

echo "== 5. logs (pagination) =="
out="$(cli logs all)" || fail "logs all"
echo "${out}" | grep -q "^199 records" || fail "logs: pagination incomplete"
ok "199 records across truncated batches"

echo "== 6. command =="
out="$(cli command set_state Off)" || fail "command"
echo "${out}" | grep -q "set_state: applied" || fail "command: not applied"
ok "command set_state Off"

# Start a long-running watch in the background, stop and restart the fake
# device; the container log must show a reconnect attempt and at least two
# successful handshakes.
echo "== 7. Reconnect =="
CLIENT_CONFIG="${CFG}" docker compose run --name fcf_it_watch -d client \
    runonly watch 1000 System_Uptime >/dev/null 2>&1
sleep 4
kill "${FAKE_PID}"; FAKE_PID=""
sleep 3
start_fake
sleep 8
log="$(docker logs fcf_it_watch 2>&1)"
echo "${log}" | grep -q "reconnect in" || fail "reconnect not triggered"
[ "$(echo "${log}" | grep -c 'session established')" -ge 2 ] || \
    fail "session not restored after reconnect"
docker kill --signal=INT fcf_it_watch >/dev/null 2>&1 || true
sleep 1
ok "reconnect + new handshake"

echo
echo "ALL SCENARIOS GREEN"
