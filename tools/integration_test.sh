#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Integrationstest des Frameworks gegen das Fake-Device (tools/fake_device.py,
# Geraeterolle mit fountain_proto als Protokollreferenz).
# Laeuft auf dem Host (braucht docker compose + python3-websockets); Aufruf:
#     bash tools/integration_test.sh
#
# Szenarien:
#   1. Unit-Tests im Container
#   2. connect() == Fountain RUNNING; info liefert die Geraeteidentitaet
#   3. read-all (alle Katalognamen explizit)
#   4. write + Readback, Remote-Rejection als Ergebnis
#   5. Log-Pull mit Pagination (gekuerzte Batches)
#   6. command set_state
#   7. Reconnect nach Serverneustart
set -euo pipefail

cd "$(dirname "$0")/.."

# Testbed-PKI fuer das Fake-Device, sein Port und die Client-Konfiguration
# (Pfad innerhalb des Containers), die auf das Fake-Device zeigt.
CA="../DO_NOT_COMMIT/CA/root/certs/ca.crt.pem"
CERT="../DO_NOT_COMMIT/CA/server/server.crt.pem"
KEY="../DO_NOT_COMMIT/CA/server/server.key.pem"
KEY_PW="${TLS_KEY_PASSWORD:-change-me}"
PORT=4444
CFG=/app/config/client.fake.json

# fail: Meldung nach stderr, aufraeumen, Skript mit Exit 1 beenden.
# ok: bestandenes Szenario melden.
fail() { echo "FAIL: $*" >&2; cleanup; exit 1; }
ok()   { echo "OK:   $*"; }

# PID des laufenden Fake-Device; leer = keines gestartet.
FAKE_PID=""
# Beendet das Fake-Device (falls gestartet) und entfernt den
# watch-Container aus Szenario 7. Laeuft auch bei jedem Skriptende (trap)
# und darf mehrfach gerufen werden.
cleanup() {
    [ -n "${FAKE_PID}" ] && kill "${FAKE_PID}" 2>/dev/null || true
    docker rm -f fcf_it_watch >/dev/null 2>&1 || true
}
trap cleanup EXIT

# Startet das Fake-Device im Hintergrund (mit --push, Ausgabe nach
# /tmp/fake_device.log), merkt die PID und bricht ab, wenn der Prozess
# nach 2 s nicht mehr lebt.
start_fake() {
    python3 tools/fake_device.py --port "${PORT}" --ca "${CA}" --cert "${CERT}" \
        --key "${KEY}" --key-password "${KEY_PW}" --push \
        > /tmp/fake_device.log 2>&1 &
    FAKE_PID=$!
    sleep 2
    kill -0 "${FAKE_PID}" || fail "fake_device startet nicht (s. /tmp/fake_device.log)"
}

# Ruft die CLI einmalig im Container mit der Fake-Konfiguration auf;
# stdout und stderr landen gemeinsam in der Ausgabe.
cli() {
    CLIENT_CONFIG="${CFG}" docker compose run --rm client runonly "$@" 2>&1
}

echo "== Build =="
docker compose build >/dev/null
docker compose run --rm client build >/dev/null || fail "Build"

echo "== 1. Unit-Tests =="
docker compose run --rm client test >/dev/null || fail "Unit-Tests"
ok "Unit-Tests"

start_fake

echo "== 2. connect/info =="
out="$(cli info)" || fail "info"
echo "${out}" | grep -q "device_id: esp32-fake01" || fail "info: Identitaet fehlt"
echo "${out}" | grep -q "session established" || fail "info: kein Fountain-RUNNING"
ok "connect() == RUNNING, ConnectionInfo vollstaendig"

echo "== 3. read-all =="
out="$(cli read-all)" || fail "read-all"
echo "${out}" | grep -q "^141 datapoints" || fail "read-all: nicht 141 Datenpunkte"
ok "read-all liefert alle 141 Datenpunkte"

echo "== 4. write =="
out="$(cli write Fon_Min_Pressure=2.2)" || fail "write"
echo "${out}" | grep -q "applied" || fail "write: nicht applied"
echo "${out}" | grep -q "Fon_Min_Pressure = 2.20 bar" || fail "write: Readback fehlt"
out="$(cli write Fon_Event_Label=99 || true)"
echo "${out}" | grep -q "out_of_range" || fail "write: out_of_range nicht erkannt"
ok "write mit Readback + Validierung"

echo "== 5. logs (Pagination) =="
out="$(cli logs all)" || fail "logs all"
echo "${out}" | grep -q "^199 records" || fail "logs: Pagination unvollstaendig"
ok "199 Records ueber gekuerzte Batches"

echo "== 6. command =="
out="$(cli command set_state Off)" || fail "command"
echo "${out}" | grep -q "set_state: applied" || fail "command: nicht applied"
ok "command set_state Off"

# Dauerlaeufer (watch) im Hintergrund starten, Fake-Device beenden und neu
# starten; im Containerlog muessen ein Reconnect-Versuch und mindestens
# zwei erfolgreiche Handshakes stehen.
echo "== 7. Reconnect =="
CLIENT_CONFIG="${CFG}" docker compose run --name fcf_it_watch -d client \
    runonly watch 1000 System_Uptime >/dev/null 2>&1
sleep 4
kill "${FAKE_PID}"; FAKE_PID=""
sleep 3
start_fake
sleep 8
log="$(docker logs fcf_it_watch 2>&1)"
echo "${log}" | grep -q "reconnect in" || fail "Reconnect nicht ausgeloest"
[ "$(echo "${log}" | grep -c 'session established')" -ge 2 ] || \
    fail "Session nach Reconnect nicht wiederhergestellt"
docker kill --signal=INT fcf_it_watch >/dev/null 2>&1 || true
sleep 1
ok "Reconnect + neuer Handshake"

echo
echo "ALLE SZENARIEN GRUEN"
