#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# fake_device.py — emuliert den LOKALEN WSS-Server der Firmware fuer
# Integrationstests des C++-Frameworks, wenn kein Geraet verfuegbar ist.
#
# Verhalten wie src/network/local_server + clientside_protocol:
#   - WSS + mTLS, Subprotocol "fountain", 1 Slot
#   - Geraet sendet hello -> erwartet hello_ack -> sendet signierten
#     ota_check-Proof -> erwartet ota_none -> RUNNING
#   - dp_read (explizite Namen ODER leere Liste = nur VOLATILE!),
#     dp_write (Batch, atomar, Readback), command, log_read/log_read_prev/
#     log_ack_prev — Antworten spiegeln task_com.c
#   - schickt auf Wunsch spontane dp_reports/device_alerts (--push)
#
# Protokoll-/Auth-Referenz: fountain_proto (fountainer_server) — dieselbe
# Bibliothek, gegen die auch die Firmware verifiziert wurde.
#
# Aufruf (Zertifikate = Testbed-PKI):
#   python3 tools/fake_device.py --port 4443 \
#       --ca .../ca.crt.pem --cert .../server.crt.pem --key .../server.key.pem \
#       [--key-password ...] [--push]
from __future__ import annotations

import argparse
import asyncio
import json
import math
import os
import ssl
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..",
                                "fountainer_server"))
from fountain_proto import auth as fp_auth          # noqa: E402
from fountain_proto.envelope import build_message   # noqa: E402

# Feste Identitaet und Auth-Parameter des emulierten Geraets; der Client
# muss denselben kid und Schluessel konfiguriert haben.
DEVICE_ID = "esp32-fake01"
SERIAL = "0000000000000F01"   # fiktive Seriennummer des Fake-Geraets
KID = "1"
KEY = bytes(range(32))   # Testbed-Golden-Key 000102...1f
FW = "4.34.0-fake"


# Datenpunkt-Store aus dem generierten Katalog des Clients ableiten — eine
# Quelle der Wahrheit auch fuer den Fake.
import re                                            # noqa: E402

GENERATED = os.path.join(os.path.dirname(__file__), "..",
                         "include/fountainer/datapoints/generated.hpp")
# Eine Zeile der Deskriptortabelle: Index, Name, Typ, Zugriff, Persistenz,
# NVS-ID, Default, Min, Max (danach folgen die UI-Metadaten).
DESC_RE = re.compile(
    r'\{(\d+), "([A-Za-z0-9_]+)", DatapointType::(\w+), Access::(\w+), '
    r'Persistence::(\w+), (\d+), ([^,]+), ([^,]+), ([^,]+), \{')


# Liest die Deskriptorzeilen aus generated.hpp und liefert pro Datenpunkt
# Typ, Zugriff, Persistenz, Default und Wertebereich (name -> dict). Bricht
# ab, wenn weniger als 100 Datenpunkte erkannt werden — dann passt das
# Zeilenformat des Generators nicht mehr zum regulaeren Ausdruck.
def parse_catalog():
    points = {}
    with open(GENERATED, encoding="utf-8") as f:
        for line in f:
            m = DESC_RE.search(line)
            if not m:
                continue
            idx, name, typ, access, persist, nvs, default, lo, hi = m.groups()

            # C++-Zahlentoken -> float; kDatapointUnbounded (keine Grenze /
            # kein Default) wird zu NaN.
            def num(token):
                token = token.strip()
                if token == "kDatapointUnbounded":
                    return math.nan
                return float(token)

            points[name] = {
                "type": typ, "access": access, "persist": persist,
                "default": num(default), "min": num(lo), "max": num(hi),
            }
    if len(points) < 100:
        raise SystemExit("generated.hpp nicht parsbar")
    return points


# Katalog einmal beim Import laden (name -> Metadaten).
CATALOG = parse_catalog()


# Startwert eines Datenpunkts im Wire-Format des jeweiligen Typs: Strings
# bekommen "fake" (RW) bzw. die Firmwareversion (RO), die Seriennummer den
# festen Wert, U64 einen 16-stelligen Hex-String, alle uebrigen ihren
# Katalog-Default (ohne Default: 0 bzw. false).
def initial_value(name, meta):
    if name == "Device_Serial_Number":
        return SERIAL
    if meta["type"] == "Str":
        return "fake" if meta["access"] == "ReadWrite" else FW
    if meta["type"] == "U64":
        return "0000000000000000"
    if meta["type"] == "Bool":
        return bool(int(meta["default"]) if not math.isnan(meta["default"]) else 0)
    d = meta["default"]
    if math.isnan(d):
        d = 0.0
    return d if meta["type"] == "F32" else int(d)


# Zustand und Verhalten des emulierten Geraets: Datenpunkt-Store, Logpuffer
# und die Protokollabwicklung einer Verbindung in der Geraeterolle (c2s).
# Der Store ueberlebt Verbindungen, solange der Prozess laeuft.
class FakeDevice:
    # push: nach dem Handshake spontane dp_reports/device_alerts senden.
    # Legt den Store mit Startwerten und 199 Logrecords (seq 1..199) an.
    def __init__(self, push: bool):
        self.push = push
        self.store = {n: initial_value(n, m) for n, m in CATALOG.items()}
        self.logs = [self._record(i) for i in range(1, 200)]
        self.busy = asyncio.Lock()   # 1 Slot wie LOCAL_SERVER_MAX_CLIENTS=1

    # Ein synthetischer Logrecord mit den Kurzfeldern eines log_batch
    # (s = Sequenznummer, u, ev, mod, lvl, t = Text).
    def _record(self, seq):
        return {"s": seq, "u": 1000 + seq, "ev": 7, "mod": 2, "lvl": 3,
                "t": f"fake record {seq}"}

    # ----- dp_write mit Firmware-Validierung ------------------------------
    # Prueft jeden Eintrag des Batches gegen den Katalog (unknown_name,
    # read_only, type_mismatch, too_long, out_of_range). Bei mindestens
    # einem Fehler wird NICHTS uebernommen: status "rejected" + errors je
    # Name. Sonst alles auf einmal: status "applied" + readback. Die
    # Pseudo-Datenpunkte Network_Save und Log_Command werden nicht
    # gespeichert; Network_Save wird als "network_save" zurueckgemeldet.
    def apply_write(self, dp: dict) -> dict:
        result: dict = {}
        batch = dict(dp)
        network_save = batch.pop("Network_Save", None)
        batch.pop("Log_Command", None)

        errors = {}
        staged = {}
        for name, value in batch.items():
            meta = CATALOG.get(name)
            if meta is None:
                errors[name] = "unknown_name"
                continue
            if meta["access"] != "ReadWrite":
                errors[name] = "read_only"
                continue
            if meta["type"] == "Bool":
                if not isinstance(value, bool):
                    errors[name] = "type_mismatch"
                    continue
                staged[name] = value
            elif meta["type"] == "Str":
                if not isinstance(value, str):
                    errors[name] = "type_mismatch"
                    continue
                if len(value) >= 64:
                    errors[name] = "too_long"
                    continue
                staged[name] = value
            elif meta["type"] == "U64":
                if not isinstance(value, str):
                    errors[name] = "type_mismatch"
                    continue
                staged[name] = value
            else:
                if isinstance(value, bool) or not isinstance(value, (int, float)):
                    errors[name] = "type_mismatch"
                    continue
                if not math.isnan(meta["min"]) and value < meta["min"]:
                    errors[name] = "out_of_range"
                    continue
                if not math.isnan(meta["max"]) and value > meta["max"]:
                    errors[name] = "out_of_range"
                    continue
                staged[name] = value if meta["type"] == "F32" else int(value)

        if errors:
            result["status"] = "rejected"
            result["errors"] = errors
            return result

        self.store.update(staged)   # atomar
        if network_save is not None:
            result["network_save"] = int(network_save)
        result["status"] = "applied"
        result["readback"] = {name: self.store[name] for name in dp
                              if name in self.store}
        return result

    # Fuehrt ein command aus: set_state mit gueltigem Zielzustand schaltet
    # nur Fon_Relay_Output (true genau bei "On"); die uebrigen bekannten
    # Kommandos werden ohne Wirkung bestaetigt. Alles andere, auch set_state
    # mit ungueltigem Ziel, wird als unknown_command abgelehnt.
    def apply_command(self, msg: dict) -> dict:
        command = msg.get("command")
        target = msg.get("target_state")
        if command == "set_state" and target in ("On", "Off", "Auto", "Manual"):
            self.store["Fon_Relay_Output"] = target == "On"
            return {"status": "applied"}
        if command in ("turn_on_duration", "restart", "reboot", "wd_fault",
                       "link_fault"):
            return {"status": "applied"}
        return {"status": "rejected", "error": "unknown_command"}

    # Body eines log_batch. prev=True (log_read_prev): hoechstens 8 Records
    # des "vorigen Boots" (boot_id 41). Sonst alle Records mit s > since,
    # absichtlich auf 40 pro Batch gekuerzt, damit der Client ueber next_seq
    # weiterblaettern muss.
    def fill_log_batch(self, since, max_records, prev):
        if prev:
            return {"boot_id": 41, "available": True,
                    "records": self.logs[:min(8, max_records)]}
        records = [r for r in self.logs if r["s"] > since]
        # Byte-Budget simulieren: hoechstens 40 Records pro Batch.
        records = records[:min(max_records, 40)]
        return {
            "boot_id": 42,
            "first_seq_available": self.logs[0]["s"],
            "next_seq": self.logs[-1]["s"] + 1,
            "dropped_count": 0,
            "overflow": False,
            "records": records,
        }

    # ----- eine Verbindung ------------------------------------------------
    # Handler pro eingehender WebSocket-Verbindung. Laeuft bereits eine
    # Session, wird die neue Verbindung sofort wieder geschlossen (nur ein
    # Slot); sonst belegt sie den Slot fuer die Dauer von _session().
    async def session(self, ws):
        if self.busy.locked():
            print("[fake] slot busy -> reject", flush=True)
            await ws.close()
            return
        async with self.busy:
            await self._session(ws)

    # Kompletter Ablauf einer Session aus Geraetesicht: hello senden,
    # hello_ack abwarten (Ablehnung -> Close 4004), signierten ota_check als
    # Proof senden, OTA-Antwort abwarten (sonst Close 4000), danach Requests
    # des Clients beantworten, bis die Verbindung endet. Zaehler, Nonces und
    # Replay-Schutz gelten nur fuer diese eine Verbindung.
    async def _session(self, ws):
        server_nonce = None
        client_nonce = "RkFLRV9DTElFTlRfTk9OQ0U="
        c2s_seq = 0
        replay = fp_auth.AntiReplay()

        # Wanduhrzeit in Millisekunden fuer das Envelope-Feld "ts".
        def now_ms():
            return int(time.time() * 1000)

        # Baut eine c2s-Nachricht und sendet sie; signiert wird nur der
        # ota_check (mit fortlaufendem c2s-Zaehler und beiden Nonces).
        # Liefert das Awaitable von ws.send zurueck.
        def send_signed(name, body, msg_id=None, in_reply_to=None):
            nonlocal c2s_seq
            msg = build_message(name, body, serial=SERIAL, msg_id=msg_id,
                                in_reply_to=in_reply_to, ts=now_ms())
            meta_needs_auth = name in ("ota_check",)
            if meta_needs_auth:
                c2s_seq += 1
                fp_auth.sign(msg, auth_key=KEY, kid=KID, seq=c2s_seq,
                             direction="c2s", device_id=DEVICE_ID,
                             server_nonce=server_nonce,
                             client_nonce=client_nonce)
            return ws.send(json.dumps(msg, separators=(",", ":")))

        # 1) hello
        hello = build_message("hello", {
            "device_id": DEVICE_ID, "protocol_version": 2, "fw_version": FW,
            "hw_rev": "0.10.0", "boot_reason": "power_on",
            "auth_schemes": ["hmac-sha256"], "auth_kids": [KID],
            "client_nonce": client_nonce,
        }, serial=SERIAL, msg_id="hello-1", ts=now_ms())
        await ws.send(json.dumps(hello, separators=(",", ":")))

        # 2) hello_ack
        ack = json.loads(await ws.recv())
        if ack.get("type") != "hello_ack" or not ack.get("accepted"):
            print("[fake] hello_ack rejected:", ack, flush=True)
            await ws.close(4004)
            return
        server_nonce = ack.get("server_nonce")

        # 3) signierter Proof
        await send_signed("ota_check", {"current_version": FW}, msg_id="chk-1")
        decision = json.loads(await ws.recv())
        if decision.get("type") not in ("ota_none", "ota_available"):
            print("[fake] unexpected ota reply:", decision, flush=True)
            await ws.close(4000)
            return
        print("[fake] session running", flush=True)

        push_task = None
        if self.push:
            push_task = asyncio.create_task(self._pusher(ws))
        try:
            async for raw in ws:
                msg = json.loads(raw)
                mtype = msg.get("type")
                reply_to = msg.get("msg_id")

                # True nur, wenn die aktuelle Nachricht ein auth-Objekt
                # traegt, die s2c-MAC stimmt und der Zaehler streng
                # gestiegen ist (Replay-Schutz).
                def verified():
                    if "auth" not in msg:
                        return False
                    ok, reason = fp_auth.verify(
                        msg, auth_key=KEY, expected_kid=KID, direction="s2c",
                        device_id=DEVICE_ID, server_nonce=server_nonce,
                        client_nonce=client_nonce)
                    if not ok:
                        print("[fake] bad auth:", reason, flush=True)
                        return False
                    return replay.check(msg["auth"]["seq"])

                # dp_read braucht keine Signatur; unbekannte Namen werden
                # im Feld "unknown" gemeldet.
                if mtype == "dp_read":
                    names = msg.get("names") or []
                    if names:
                        dp = {}
                        unknown = []
                        for n in names:
                            if n in self.store:
                                dp[n] = self.store[n]
                            else:
                                unknown.append(n)
                        body = {"dp": dp}
                        if unknown:
                            body["unknown"] = unknown
                    else:
                        # Firmware-Eigenheit: leere Liste = nur VOLATILE!
                        body = {"dp": {n: v for n, v in self.store.items()
                                       if CATALOG[n]["persist"] == "Volatile"}}
                    out = build_message("dp_report", body, serial=SERIAL,
                                        in_reply_to=reply_to, ts=now_ms())
                    await ws.send(json.dumps(out, separators=(",", ":")))
                # dp_write/command: ohne gueltige Signatur wird mit
                # status "rejected", error "auth" geantwortet.
                elif mtype == "dp_write":
                    result = (self.apply_write(msg.get("dp") or {}) if verified()
                              else {"status": "rejected", "error": "auth"})
                    out = build_message("dp_write_result", result, serial=SERIAL,
                                        in_reply_to=reply_to, ts=now_ms())
                    await ws.send(json.dumps(out, separators=(",", ":")))
                elif mtype == "command":
                    result = (self.apply_command(msg) if verified()
                              else {"status": "rejected", "error": "auth"})
                    out = build_message("command_result", result, serial=SERIAL,
                                        in_reply_to=reply_to, ts=now_ms())
                    await ws.send(json.dumps(out, separators=(",", ":")))
                # Log-Pull: unsignierte Anfragen bleiben OHNE Antwort (der
                # Client laeuft in den Timeout); max_records wird auf 128
                # begrenzt.
                elif mtype in ("log_read", "log_read_prev"):
                    if not verified():
                        continue
                    body = self.fill_log_batch(msg.get("since_seq", 0),
                                               min(int(msg.get("max_records", 64)),
                                                   128),
                                               mtype == "log_read_prev")
                    out = build_message("log_batch", body, serial=SERIAL,
                                        in_reply_to=reply_to, ts=now_ms())
                    await ws.send(json.dumps(out, separators=(",", ":")))
                elif mtype == "log_ack_prev":
                    ok = verified()
                    out = build_message("log_ack_result", {"ok": bool(ok)},
                                        serial=SERIAL, in_reply_to=reply_to,
                                        ts=now_ms())
                    await ws.send(json.dumps(out, separators=(",", ":")))
                else:
                    print("[fake] ignoring", mtype, flush=True)
        finally:
            if push_task:
                push_task.cancel()
            print("[fake] session closed", flush=True)

    # Hintergrundtask bei --push: zaehlt alle 3 s System_Uptime hoch und
    # sendet einen spontanen dp_report (mit eigenem seq, ohne in_reply_to);
    # jeder fuenfte Durchlauf schickt zusaetzlich einen device_alert. Laeuft,
    # bis die Session den Task abbricht.
    async def _pusher(self, ws):
        seq = 0
        while True:
            await asyncio.sleep(3)
            seq += 1
            self.store["System_Uptime"] = int(self.store["System_Uptime"]) + 3
            report = build_message("dp_report", {
                "seq": seq,
                "dp": {"System_Uptime": self.store["System_Uptime"]},
            }, serial=SERIAL, ts=int(time.time() * 1000))
            await ws.send(json.dumps(report, separators=(",", ":")))
            if seq % 5 == 0:
                alert = build_message("device_alert", {
                    "code": "TEST_ALERT", "severity": "info",
                    "detail": "fake alert " + str(seq),
                }, serial=SERIAL, ts=int(time.time() * 1000))
                await ws.send(json.dumps(alert, separators=(",", ":")))


# Kommandozeile auswerten, TLS-Serverkontext mit Pflicht-Clientzertifikat
# aufbauen und den WSS-Server (Subprotocol "fountain", Frames bis 64 KiB)
# starten. Laeuft, bis der Prozess beendet wird.
async def main():
    import websockets

    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=4443)
    parser.add_argument("--ca", required=True)
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--key-password", default=None)
    parser.add_argument("--push", action="store_true",
                        help="spontane dp_reports/device_alerts senden")
    args = parser.parse_args()

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(args.cert, args.key, password=args.key_password)
    ctx.load_verify_locations(args.ca)
    ctx.verify_mode = ssl.CERT_REQUIRED   # mTLS wie die Firmware

    device = FakeDevice(push=args.push)
    async with websockets.serve(device.session, args.host, args.port, ssl=ctx,
                                subprotocols=["fountain"], max_size=64 * 1024):
        print(f"[fake] {DEVICE_ID} listening on wss://{args.host}:{args.port}/ws",
              flush=True)
        await asyncio.Future()


if __name__ == "__main__":
    asyncio.run(main())
