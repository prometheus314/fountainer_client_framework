#!/usr/bin/env bash
# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# Integrationstest der Transportbasis gegen den lokalen mTLS-Testserver.
# Laeuft auf dem Host (braucht docker compose); Aufruf:
#     bash tools/integration_test.sh
#
# Szenarien (Konzept §60-§63):
#   1. Unit-Tests im Container
#   2. Verbindung + Echo (TX/RX ueber den DebugProtocolHandler)
#   3. Server weg -> ReconnectWait mit Backoff
#   4. Server wieder da -> automatischer Reconnect
#   5. SIGINT -> sauberes Shutdown, Exit-Code 0
#   6. Falsche CA -> authentication, langsamer Retry (kein Endlos-Reconnect)
set -euo pipefail

cd "$(dirname "$0")/.."

fail() { echo "FAIL: $*" >&2; exit 1; }
ok()   { echo "OK:   $*"; }

# Wartet, bis das Log des Containers $1 das Muster $2 enthaelt (Timeout $3 s)
wait_for_log() {
    local container="$1" pattern="$2" timeout="${3:-30}" waited=0
    while ! docker logs "${container}" 2>&1 | grep -q "${pattern}"; do
        sleep 1
        waited=$((waited + 1))
        if [ "${waited}" -ge "${timeout}" ]; then
            docker logs --tail 20 "${container}" >&2 || true
            fail "'${pattern}' nicht in ${container}-Log (${timeout}s)"
        fi
    done
}

echo "== Build =="
docker compose build >/dev/null
docker compose down --remove-orphans >/dev/null 2>&1 || true

echo "== 1. Unit-Tests =="
docker compose run --rm client test >/dev/null || fail "Unit-Tests"
ok "Unit-Tests"

echo "== 2. Verbindung + Echo =="
docker compose up -d test-server >/dev/null 2>&1
docker compose up -d client >/dev/null 2>&1
wait_for_log fountainer_client "CONNECTION connected" 60
wait_for_log fountainer_client "message received: hello from test_server" 15
wait_for_log fountainer_client "message received: ping from fountainer_client" 15
ok "mTLS + WSS + Echo (TX und RX)"

echo "== 3. Server weg -> Backoff =="
docker compose stop test-server >/dev/null 2>&1
wait_for_log fountainer_client "reconnect in" 30
ok "ReconnectWait mit Backoff"

echo "== 4. Server wieder da -> Reconnect =="
marker=$(docker logs fountainer_client 2>&1 | grep -c "CONNECTION connected" || true)
docker compose start test-server >/dev/null 2>&1
waited=0
until [ "$(docker logs fountainer_client 2>&1 | grep -c 'CONNECTION connected')" -gt "${marker}" ]; do
    sleep 2
    waited=$((waited + 2))
    [ "${waited}" -ge 90 ] && fail "kein automatischer Reconnect nach 90s"
done
ok "automatischer Reconnect"

echo "== 5. SIGINT -> sauberes Shutdown =="
docker compose stop client >/dev/null 2>&1   # stop_signal: SIGINT
exit_code=$(docker inspect --format '{{.State.ExitCode}}' fountainer_client)
[ "${exit_code}" = "0" ] || fail "Exit-Code ${exit_code} statt 0"
docker logs fountainer_client 2>&1 | grep -q "APP        stopped" ||
    fail "kein 'APP stopped' im Log"
ok "SIGINT -> Exit-Code 0"

echo "== 6. Falsche CA -> authentication =="
badca_log=$(docker compose run --rm --entrypoint bash client -c '
    openssl req -x509 -newkey rsa:2048 -nodes -keyout /tmp/badca.key \
        -out /tmp/badca.crt -days 1 -subj "/CN=Evil Test CA" >/dev/null 2>&1
    cmake --build /app/build -j"$(nproc)" >/dev/null 2>&1
    timeout 10 /app/build/fountainer_client /app/config/client.badca.json 2>&1
    exit 0')
echo "${badca_log}" | grep -q "\[authentication\]" ||
    fail "TLS-Fehler nicht als authentication klassifiziert"
echo "${badca_log}" | grep -q "reconnect in 300 seconds" ||
    fail "kein langsamer Auth-Retry (300s)"
ok "authentication-Klassifizierung + langsamer Retry"

docker compose down >/dev/null 2>&1 || true

echo
echo "Alle Integrationstests bestanden."
