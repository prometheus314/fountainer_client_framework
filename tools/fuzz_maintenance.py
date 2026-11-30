#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
"""fuzz_maintenance.py — adversariale Testkampagne gegen den LOKALEN Fountain-
Server eines Devkits (Port 4443). Baut auf fountain_proto (DeviceSession) auf,
also der Fountain-SERVER-Rolle, genau wie local_maintenance_client.py.

HARTE SICHERHEITSSPERRE: laeuft NUR gegen device_id 'esp32-441bf6cef784' und NIE gegen
192.168.1.51 (Produktionspumpe). Bei Verstoss sofortiger Abbruch.

Phasen (Subkommandos):
  values    P1  dp_write-Wertfuzzing (out-of-range/typ/zu lang/NaN/Inf)
  commands  P2  command-Fuzzing (unbekannt, fehlende/falsche Felder)
  protocol  P3  kaputte Frames, Uebergroesse, falsche MAC/kid/Replay
  parallel  P4  gleichzeitige Requests auf EINER Session (asyncio.gather)
  sessions  P5  zwei parallele Sessions schreiben ueberlappend (Konkurrenz)
  websim    P6  Web-UI-Anfragemuster (Config-Snapshot + Log-Poller + Write)
  flood     P7  Rate-Limit-Flut (viele Requests schnell)
  all           P1..P7 nacheinander

Hinweis: Der lokale Server hat nur 2 gleichzeitige Slots. Nach dichter
Wechsellast klingen gerade geschlossene TLS-Sockets kurz nach; die
Mehrsession-Phase (P5) braucht BEIDE Slots gleichzeitig. Fuer einen sauberen
'all'-Durchlauf das Geraet vorher frisch resetten; einzelne Phasen laufen
jederzeit. Kein Slot-Leak (jeder Close gibt den Slot frei) — reine
TLS-Teardown-Latenz gegen das 2-Slot-Limit.
"""
import argparse
import asyncio
import json
import ssl
import sys
from pathlib import Path

import websockets

ROOT = Path(__file__).resolve().parent
# fountain_proto liegt im Server-Repo (Nachbarordner) — nur als Bibliothek.
SERVER = ROOT.parent.parent / "fountainer_server"
sys.path.insert(0, str(SERVER))
from fountain_proto import auth                         # noqa: E402
from fountain_proto.devices import DeviceRegistry       # noqa: E402
from fountain_proto.envelope import build_message       # noqa: E402
from fountain_proto.session import DeviceSession        # noqa: E402

# Testbed-PKI (CA und Client-Zertifikat des Service-Tools).
CA = SERVER.parent / "DO_NOT_COMMIT" / "CA"
# Sicherheitssperre: diese Hosts werden nie angesprochen, und nur diese
# device_id ist als Ziel zugelassen (Pruefung in main()).
FORBIDDEN_HOSTS = {"192.168.1.51"}
ALLOWED_DEVICE = "esp32-441bf6cef784"

# RW-Datenpunkte: Typ + (min, max, constraint-sicherer Gueltigwert). Der
# Gueltigwert respektiert die Cross-Field-Constraints des Geraets (Min<Max
# etc.), nachdem die Baseline unten geseedet wurde. Autoritativ ist das Geraet.
RW_NUM = {
    "Fon_Min_Pressure":   ("f32", 0.0, 10.0, 1.5),
    "Fon_Max_Pressure":   ("f32", 0.0, 10.0, 7.0),
    "Fon_Min_On_Time":    ("u16", 0, 65535, 30),
    "Fon_Max_On_Time":    ("u16", 10, 65535, 240),
    "Fon_Report_Interval":("u16", 1, 3600, 60),
    "Fon_Sensor_Offset":  ("i16", -5000, 5000, 0),
    "Fon_Event_Label":    ("u8", 0, 7, 3),        # VOLATILE, kein NVS
    "Fon_Fault_Ack":      ("u8", 0, 1, 0),        # VOLATILE
}

# Konsistente Startbasis (haelt alle Cross-Field-Constraints ein), damit die
# Einzelfeld-"Gueltig"-Schreibvorgaenge nicht an Nachbar-Constraints scheitern.
BASELINE = {
    "Fon_Alert_Low_Pressure": 0.2, "Fon_Min_Pressure": 1.0,
    "Fon_Max_Pressure": 8.0, "Fon_Alert_High_Pressure": 9.5,
    "Fon_Min_On_Time": 20, "Fon_Dry_Run_Detect_Time": 30, "Fon_Max_On_Time": 300,
}
RW_STR = ["Network_SSID"]      # STR RW (DP_STR_MAX = 64)
RW_BOOL = ["Fon_Pressure_Manual"]

# Zaehler aller Einzelpruefungen der Kampagne (bestimmen den Exit-Code).
PASS, FAIL = 0, 0


# Wertet eine Einzelpruefung aus: Ergebniszeile ausgeben und PASS bzw. FAIL
# hochzaehlen. Bricht die Kampagne bei einem Fehlschlag nicht ab.
def check(cond, label):
    global PASS, FAIL
    if cond:
        PASS += 1; print(f"  ok   {label}")
    else:
        FAIL += 1; print(f"  FAIL {label}")


# Der lokale Server hat einen Token-Bucket (Kapazitaet 20, Refill 5/s). Fuer
# Validierungstests (die eine Antwort brauchen) unter dieser Rate bleiben:
# ~4/s + timeout-robust. (Die absichtliche Flut macht P7.)
PACE = 0.25


# Getakteter dp_write: wartet PACE, damit das Rate-Limit des Geraets nicht
# greift. Ein Timeout wird nicht geworfen, sondern als Pseudo-Ergebnis
# {"status": "timeout"} geliefert — die Pruefung schlaegt dann fehl.
async def dpw(s, dp):
    await asyncio.sleep(PACE)
    try:
        return await s.dp_write(dp)
    except asyncio.TimeoutError:
        return {"status": "timeout"}


# Getaktetes command mit beliebigen Zusatzfeldern (kw); Timeout wie bei
# dpw() als {"status": "timeout"}.
async def cmd(s, name, **kw):
    await asyncio.sleep(PACE)
    try:
        return await s.command(name, **kw)
    except asyncio.TimeoutError:
        return {"status": "timeout"}


# Getakteter dp_read; bei Timeout kommt ein leeres {"dp": {}} zurueck,
# sodass Aufrufer ohne Sonderfall auf ["dp"] zugreifen koennen.
async def dpr(s, names):
    await asyncio.sleep(PACE)
    try:
        return await s.dp_read(names)
    except asyncio.TimeoutError:
        return {"dp": {}}


# TLS-Clientkontext fuer mTLS: prueft das Geraetezertifikat gegen die
# Testbed-CA und weist sich mit dem Zertifikat service-tool-01 aus. Die
# Hostnamenpruefung ist aus, weil das Geraet per IP angesprochen wird.
def tls_context():
    c = ssl.create_default_context(ssl.Purpose.SERVER_AUTH,
                                   cafile=str(CA / "root" / "certs" / "ca.crt.pem"))
    c.check_hostname = False
    c.load_cert_chain(str(CA / "clients" / "service-tool-01.crt"),
                      str(CA / "clients" / "service-tool-01.key"))
    return c


# Empfangsschleife einer Verbindung: reicht jeden JSON-Frame an die
# DeviceSession weiter (Antwortkorrelation). Nicht parsbare Frames werden
# uebergangen; die Schleife endet still, wenn die Verbindung schliesst.
async def recv_loop(ws, sess):
    try:
        async for raw in ws:
            try:
                sess and await sess._dispatch(json.loads(raw))
            except json.JSONDecodeError:
                pass
    except websockets.ConnectionClosed:
        pass


class Conn:
    """Eine verbundene, per Handshake etablierte Fountain-Session."""
    # Merkt nur die Zieldaten; verbunden wird erst in __aenter__.
    def __init__(self, host, port, device):
        self.host, self.port, self.device = host, port, device
        self.ws = self.sess = self.task = None

    # Baut WSS + mTLS auf, fuehrt den Fountain-Handshake in der Server-Rolle
    # durch und startet die Empfangsschleife. Bis zu 5 Versuche mit je 3 s
    # Pause; danach RuntimeError mit dem letzten Fehler.
    async def __aenter__(self):
        uri = f"wss://{self.host}:{self.port}/ws"
        # Der lokale Server hat nur 2 Slots; nach dichter Wechsellast koennen
        # gerade geschlossene TLS-Sockets kurz nachhaengen. Wie ein echter
        # Client mit Auto-Reconnect: ein paar Versuche mit Backoff.
        last = None
        for attempt in range(5):
            try:
                self.ws = await websockets.connect(
                    uri, subprotocols=["fountain"], ssl=tls_context(),
                    max_size=65536, open_timeout=15)
                self.sess = DeviceSession(self.ws, self.device)
                if not await self.sess.handshake():
                    raise RuntimeError("Fountain-Handshake fehlgeschlagen")
                self.task = asyncio.create_task(recv_loop(self.ws, self.sess))
                return self
            except Exception as e:  # noqa: BLE001
                last = e
                if self.ws:
                    try:
                        await self.ws.close()
                    except Exception:
                        pass
                    self.ws = None
                await asyncio.sleep(3)
        raise RuntimeError(f"Verbindung nach Retries fehlgeschlagen: {last}")

    # Empfangsschleife abbrechen und den WebSocket schliessen, damit das
    # Geraet den Slot wieder freigibt. Exceptions aus dem with-Block werden
    # nicht unterdrueckt.
    async def __aexit__(self, *exc):
        if self.task:
            self.task.cancel()
        if self.ws:
            await self.ws.close()

    # Rohe (selbst signierte) s2c-Control-Nachricht senden — fuer P3-Tamper.
    # Umgeht die DeviceSession: der Aufrufer bestimmt seq selbst (Replay),
    # und tamper darf die fertig signierte Nachricht vor dem Senden
    # verfaelschen. Auf eine Antwort wird nicht gewartet.
    async def send_signed_raw(self, name, body, *, seq, tamper=None):
        s = self.sess
        msg = build_message(name, body, msg_id=f"raw-{seq}")
        auth.sign(msg, auth_key=s.auth_key, kid=s.kid, seq=seq, direction="s2c",
                  device_id=s.device_id, server_nonce=s.server_nonce,
                  client_nonce=s.client_nonce)
        if tamper:
            tamper(msg)
        await self.ws.send(json.dumps(msg))


# ---------------------------------------------------------------------------
# P1 — dp_write-Wertfuzzing
# ---------------------------------------------------------------------------
# Testet die Wertvalidierung von dp_write auf einer Session. Erwartet:
# gueltige Werte -> "applied"; Werte ueber Max / unter Min, falscher JSON-
# Typ, "inf" als String, zu langer String, unbekannter oder Read-only-
# Datenpunkt -> "rejected"; ein integraler Float (10.0) fuer einen
# Ganzzahl-Datenpunkt -> "applied". Zum Schluss die Atomaritaet: ein Batch
# mit einem gueltigen und einem ungueltigen Wert wird komplett verworfen,
# der gueltige Datenpunkt behaelt nachweislich (Read davor/danach) seinen
# alten Wert.
async def phase_values(conn):
    print("P1 dp_write-Wertfuzzing:")
    s = conn.sess
    # Konsistente Baseline seeden (ein atomarer Batch).
    rb = await dpw(s, BASELINE)
    check(rb.get("status") == "applied", "Baseline (konsistente Constraints) -> applied")
    for name, (typ, lo, hi, valid) in RW_NUM.items():
        r = await dpw(s, {name: valid})
        check(r.get("status") == "applied", f"{name}={valid} -> applied")
        # ueber max
        r = await dpw(s, {name: hi + 1})
        check(r.get("status") == "rejected", f"{name}={hi+1} (>max) -> rejected")
        # unter min (nur wo aussagekraeftig)
        if lo != 0 or typ == "i16":
            r = await dpw(s, {name: lo - 1})
            check(r.get("status") == "rejected", f"{name}={lo-1} (<min) -> rejected")
        # falscher Typ (String fuer Zahl)
        r = await dpw(s, {name: "not-a-number"})
        check(r.get("status") == "rejected", f"{name}='str' -> rejected (type)")
    # Inf als String -> type_mismatch
    r = await dpw(s, {"Fon_Sensor_Scale": "inf"})
    check(r.get("status") == "rejected", "Fon_Sensor_Scale='inf' -> rejected")
    # integraler Float 10.0 (DeviceSession castet auf int) -> applied
    r = await dpw(s, {"Fon_Report_Interval": 10.0})
    check(r.get("status") == "applied", "Fon_Report_Interval=10.0 -> applied")
    # zu langer String
    for name in RW_STR:
        r = await dpw(s, {name: "x" * 200})
        check(r.get("status") == "rejected", f"{name}=200 Zeichen -> rejected (too_long)")
        r = await dpw(s, {name: "TestNet"})
        check(r.get("status") == "applied", f"{name}='TestNet' -> applied")
    # Bool
    for name in RW_BOOL:
        r = await dpw(s, {name: True})
        check(r.get("status") == "applied", f"{name}=true -> applied")
        r = await dpw(s, {name: 5})
        check(r.get("status") == "rejected", f"{name}=5 -> rejected (type)")
    # unbekannter Datenpunkt
    r = await dpw(s, {"Does_Not_Exist": 1})
    check(r.get("status") == "rejected", "unbekannter DP -> rejected")
    # read-only
    r = await dpw(s, {"Fon_Current_State": 2})
    check(r.get("status") == "rejected", "RO-DP schreiben -> rejected")
    # gemischter Batch (gueltig+ungueltig) -> alles verworfen
    before = (await dpr(s, ["Fon_Report_Interval"]))["dp"].get("Fon_Report_Interval")
    r = await dpw(s, {"Fon_Report_Interval": 55, "Fon_Max_On_Time": 1})
    after = (await dpr(s, ["Fon_Report_Interval"]))["dp"].get("Fon_Report_Interval")
    check(r.get("status") == "rejected" and before == after,
          "gemischter Batch -> rejected, atomar (nichts committet)")


# ---------------------------------------------------------------------------
# P2 — command-Fuzzing
# ---------------------------------------------------------------------------
# Testet die Validierung von command auf einer Session. Erwartet:
# set_state mit gueltigem Ziel -> "applied"; unbekannter Zielzustand,
# fehlendes target_state und unbekanntes Kommando -> "rejected". Fuer
# turn_on_duration (normaler und absurd grosser Wert) genuegt eine
# definierte Antwort (applied oder rejected, kein Timeout); eine Ablehnung
# des normalen Werts darf nicht unknown_command lauten. Zum Schluss wird
# wieder set_state Auto gesendet (sicherer Endzustand, ungeprueft).
async def phase_commands(conn):
    print("P2 command-Fuzzing:")
    s = conn.sess
    r = await cmd(s, "set_state", target_state="Auto")
    check(r.get("status") == "applied", "set_state Auto -> applied")
    r = await cmd(s, "set_state", target_state="Nonsense")
    check(r.get("status") == "rejected", "set_state Nonsense -> rejected")
    r = await cmd(s, "set_state")  # ohne target_state
    check(r.get("status") == "rejected", "set_state ohne target -> rejected")
    r = await cmd(s, "voellig_unbekannt")
    check(r.get("status") == "rejected", "unbekanntes Kommando -> rejected")
    # turn_on_duration: bei gelatchtem Pumpen-Fault verweigert die Pumpenlogik
    # das manuelle Einschalten (Sicherheit) -> rejected/not_permitted. Ohne
    # Fault -> applied. Beides ist eine definierte, korrekte Antwort.
    r = await cmd(s, "turn_on_duration", duration_steps=4)
    check(r.get("status") in ("applied", "rejected"),
          f"turn_on_duration 4 -> definierte Antwort ({r.get('status')}"
          f"/{r.get('error','')})")
    if r.get("status") == "rejected":
        check(r.get("error") != "unknown_command",
              "bekanntes Kommando NICHT als unknown_command gemeldet")
    r = await cmd(s, "turn_on_duration", duration_steps=10**9)
    check(r.get("status") in ("applied", "rejected"),
          "turn_on_duration riesig -> definierte Antwort")
    # sicherer Endzustand
    await cmd(s, "set_state", target_state="Auto")


# ---------------------------------------------------------------------------
# P3 — Protokoll-/Transport-Fuzzing (jeweils frische Session, Geraet muss
#      stabil bleiben)
# ---------------------------------------------------------------------------
# Testet die Robustheit gegen kaputte Frames, je Fall auf einer frischen
# Session: (a) vier Nicht-JSON-Frames — erwartet wird, dass das Geraet die
# Session nach 3 Strikes schliesst; (b) ein Frame > 4096 Bytes — erwartet
# wird ein Close wegen des Frame-Limits; (c) Control-Frames mit falscher
# MAC, falschem kid und wiederholtem seq — erwartet wird, dass sie
# verworfen werden und die Session weiter auf dp_read antwortet;
# (d) ein Binaerframe — erwartet wird, dass er ignoriert wird.
# (a) und (b) schlagen fehl, wenn das Geraet die Session nicht innerhalb
# von 5 s schliesst.
async def phase_protocol(host, port, device):
    print("P3 Protokoll-/Transport-Fuzzing:")

    # (a) kaputtes JSON: 3 Strikes -> Close. Danach Geraet noch erreichbar.
    async with Conn(host, port, device) as c:
        closed = False
        try:
            for _ in range(4):
                await c.ws.send("das ist kein json {{{")
                await asyncio.sleep(0.2)
            # Nach 3 Strikes schliesst das Geraet die Session.
            await asyncio.wait_for(c.ws.wait_closed(), timeout=5)
            closed = True
        except websockets.ConnectionClosed:
            closed = True   # schon waehrend des Sendens geschlossen
        except asyncio.TimeoutError:
            closed = False  # Geraet hat die Session offen gelassen
        check(closed, "kaputtes JSON -> Session geschlossen (kein Crash)")

    # (b) Uebergroesse > 4096 -> Frame-Limit -> Close.
    async with Conn(host, port, device) as c:
        closed = False
        try:
            await c.ws.send(json.dumps({"v": 2, "type": "dp_read",
                                        "names": [], "pad": "A" * 5000}))
            await asyncio.wait_for(c.ws.wait_closed(), timeout=5)
            closed = True
        except websockets.ConnectionClosed:
            closed = True
        except asyncio.TimeoutError:
            closed = False
        check(closed, "Uebergroesse >4096 -> Close (kein Crash)")

    # (c) falsche MAC / kid / Replay auf einer gueltigen Session.
    async with Conn(host, port, device) as c:
        # gueltig seq=1
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 2}}, seq=1)
        # falsche MAC seq=2
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 3}}, seq=2,
                                tamper=lambda m: m["auth"].update(mac="AAAA" + m["auth"]["mac"][4:]))
        # falscher kid seq=3
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 4}}, seq=3,
                                tamper=lambda m: m["auth"].update(kid="99"))
        # Replay: seq=1 erneut
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 5}}, seq=1)
        await asyncio.sleep(0.5)
        # Session muss noch leben + auf gueltigen Request antworten.
        r = await c.sess.dp_read([])
        check(isinstance(r.get("dp"), dict) and len(r["dp"]) > 0,
              "nach MAC/kid/Replay-Muell: Session stabil, dp_read ok")

    # (d) Binaerframe -> ignoriert.
    async with Conn(host, port, device) as c:
        try:
            await c.ws.send(b"\x00\x01\x02\x03")
            await asyncio.sleep(0.3)
            r = await c.sess.dp_read([])
            check(len(r.get("dp", {})) > 0, "Binaerframe ignoriert, Session ok")
        except Exception:
            check(False, "Binaerframe: Session unerwartet tot")


# ---------------------------------------------------------------------------
# P4 — gleichzeitige Requests auf EINER Session
# ---------------------------------------------------------------------------
# Testet die Antwortkorrelation bei fuenf gleichzeitig abgesetzten
# Requests (dp_read, 2x dp_write, command, log_read) auf einer Session.
# Erwartet: jeder Request bekommt seine eigene Antwort, keiner endet mit
# einer Exception (Timeout, falsche Zuordnung); Statusfelder sind nur
# "applied" oder "rejected" (sonst AssertionError, der die Kampagne
# abbricht).
async def phase_parallel(conn):
    print("P4 Parallel-Requests (eine Session):")
    s = conn.sess
    results = await asyncio.gather(
        s.dp_read([]),
        s.dp_write({"Fon_Event_Label": 1}),
        s.command("set_state", target_state="Auto"),
        s.log_read(0, max_records=8),
        s.dp_write({"Fon_Event_Label": 6}),
        return_exceptions=True,
    )
    ok = all(not isinstance(r, Exception) for r in results)
    check(ok, "5 gleichzeitige Requests korrekt korreliert (keine Exceptions)")
    statuses_ok = all(r.get("status") in (None, "applied", "rejected")
                      for r in results if isinstance(r, dict))
    check(statuses_ok, "alle Antworten tragen einen gueltigen Status")


# ---------------------------------------------------------------------------
# P5 — zwei parallele Sessions, ueberlappende Constrained-Writes
# ---------------------------------------------------------------------------
# Testet die Cross-Field-Validierung unter Konkurrenz: zwei gleichzeitige
# Sessions schreiben je 24-mal widerspruechliche Werte, A auf
# Fon_Min_Pressure, B auf Fon_Max_Pressure. Erwartet: das Geraet lehnt
# jeden Write ab, der Min >= Max ergaebe, sodass in fuenf anschliessenden
# Reads stets Min < Max gilt, und beide Sessions bleiben benutzbar. Wie
# viele Writes angenommen werden, ist nicht festgelegt (nur Ausgabe).
async def phase_sessions(host, port, device):
    print("P5 Konkurrenz zweier Sessions (Cross-Field-Constraint):")
    async with Conn(host, port, device) as a, Conn(host, port, device) as b:
        # Startbasis: Min<Max mit Luft.
        await a.sess.dp_write({"Fon_Alert_Low_Pressure": 0.2,
                               "Fon_Min_Pressure": 1.0, "Fon_Max_Pressure": 8.0,
                               "Fon_Alert_High_Pressure": 9.5})

        applied = {"a": 0, "b": 0}

        # Schreibt die Werte nacheinander auf einen Datenpunkt und zaehlt
        # unter tag die angenommenen Writes; Fehler werden uebergangen.
        async def hammer(tag, conn, key, values):
            # Getaktet unter das Rate-Limit (5/s pro Session).
            for v in values:
                await asyncio.sleep(0.2)
                try:
                    r = await conn.sess.dp_write({key: v})
                    if r.get("status") == "applied":
                        applied[tag] += 1
                except Exception:
                    pass

        # Ueberlappende, teils widerspruechliche Werte auf Min/Max: einige
        # koennen nur bestehen, wenn der jeweils andere gerade "passt" — genau
        # das Muster, das ohne den TOCTOU-Fix Min>=Max erzeugt haette.
        mins = [1.0, 4.5, 2.0, 5.5, 3.0, 6.5, 2.5, 5.0] * 3
        maxs = [7.0, 2.5, 6.0, 3.5, 5.0, 2.2, 6.5, 3.0] * 3
        await asyncio.gather(
            hammer("a", a, "Fon_Min_Pressure", mins),
            hammer("b", b, "Fon_Max_Pressure", maxs),
        )
        print(f"  (applied: A={applied['a']}, B={applied['b']} von je {len(mins)})")
        # Endzustand konsistent pruefen (mehrere Snapshots).
        worst_ok = True
        for _ in range(5):
            dp = (await a.sess.dp_read(["Fon_Min_Pressure",
                                        "Fon_Max_Pressure"]))["dp"]
            if not (dp["Fon_Min_Pressure"] < dp["Fon_Max_Pressure"]):
                worst_ok = False
            await asyncio.sleep(0.2)
        check(worst_ok, "Endzustand IMMER konsistent: Min < Max (keine Race)")
        # Beide Sessions noch am Leben.
        r = await b.sess.dp_read([])
        check(len(r.get("dp", {})) > 0, "zweite Session nach Konkurrenz noch ok")


# ---------------------------------------------------------------------------
# P6 — Web-UI-Anfragemuster
# ---------------------------------------------------------------------------
# Datenpunkte, die die Web-UI beim Oeffnen der Konfigurationsseite in
# einem benannten dp_read abfragt.
CONFIG_SNAPSHOT_NAMES = [
    "Network_DHCP", "Network_IP_Address", "Network_Subnetmask",
    "Network_Gateway", "Network_Server", "Network_Server_Port", "Network_SSID",
    "Device_SW_Version", "Device_HW_Version", "Device_Serial_Number",
    "Device_Build_Version",
]


# Spielt das Anfragemuster der Web-UI auf einer Session nach: benannter
# Config-Snapshot, drei Runden Log-Polling ueber next_seq und mittendrin
# ein Benutzerklick (set_state Auto, dp_write). Erwartet: der Snapshot
# liefert ein dp-Objekt, das Log-Polling laeuft ohne Fehler durch, command
# und dp_write werden "applied".
async def phase_websim(conn):
    print("P6 Webserver-Anfragesimulation:")
    s = conn.sess
    snap = await s.dp_read(CONFIG_SNAPSHOT_NAMES)
    check(isinstance(snap.get("dp"), dict), "Config-Snapshot (benannte dp_read) ok")
    # Log-Poller (ein paar Runden)
    last = 0
    got = 0
    for _ in range(3):
        lb = await s.log_read(last, max_records=32)
        recs = lb.get("records", [])
        got += len(recs)
        last = lb.get("next_seq", last)
        await asyncio.sleep(0.5)
    check(isinstance(last, int), f"Log-Poller ok ({got} Records)")
    # Klick mittendrin: set_state + dp_write
    r = await s.command("set_state", target_state="Auto")
    check(r.get("status") == "applied", "UI-Klick set_state Auto -> applied")
    r = await s.dp_write({"Fon_Report_Interval": 15})
    check(r.get("status") == "applied", "UI dp_write -> applied + readback"
          if r.get("readback") else "UI dp_write -> applied")


# ---------------------------------------------------------------------------
# P7 — Flood / Rate-Limit
# ---------------------------------------------------------------------------
# Testet das Rate-Limit: 200 unsignierte dp_read ohne Pause auf einer
# Session, die Antworten werden nicht ausgewertet. Erwartet: das Geraet
# uebersteht die Flut (ob es die Session dabei schliesst, ist egal und
# wird nur protokolliert) und nimmt danach eine neue Session an, die auf
# dp_read antwortet. Nur diese zweite Pruefung kann fehlschlagen.
async def phase_flood(host, port, device):
    print("P7 Flood / Rate-Limit:")
    async with Conn(host, port, device) as c:
        closed = False
        try:
            for i in range(200):
                await c.ws.send(json.dumps(build_message(
                    "dp_read", {"names": []}, msg_id=f"f-{i}")))
            await asyncio.sleep(1.0)
        except websockets.ConnectionClosed:
            closed = True
        check(True, f"200 Requests Flut verkraftet (closed={closed}, kein Crash)")
    # Geraet danach noch erreichbar?
    await asyncio.sleep(1.0)
    async with Conn(host, port, device) as c:
        r = await c.sess.dp_read([])
        check(len(r.get("dp", {})) > 0, "Geraet nach Flood weiter erreichbar")


# ---------------------------------------------------------------------------
# Einstieg: Argumente pruefen, Sicherheitssperre durchsetzen (gesperrter
# Host oder fremde device_id -> sofortiger Abbruch), Geraetedaten aus der
# Registry laden und die gewaehlte(n) Phase(n) ausfuehren. Rueckgabe 1,
# sobald mindestens eine Pruefung fehlgeschlagen ist, sonst 0.
async def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("phase", choices=["values", "commands", "protocol",
                                       "parallel", "sessions", "websim",
                                       "flood", "all"])
    ap.add_argument("--host", required=True)
    ap.add_argument("--port", type=int, default=4443)
    ap.add_argument("--device", default=ALLOWED_DEVICE)
    ap.add_argument("--registry", default=str(SERVER / "devices.json"))
    args = ap.parse_args()

    # HARTE SICHERHEITSSPERRE
    if args.host in FORBIDDEN_HOSTS:
        sys.exit(f"ABBRUCH: Host {args.host} ist gesperrt (Produktionspumpe).")
    if args.device != ALLOWED_DEVICE:
        sys.exit(f"ABBRUCH: nur {ALLOWED_DEVICE} erlaubt (nicht {args.device}).")

    device = DeviceRegistry.from_json(args.registry).get(args.device)
    if device is None:
        sys.exit(f"FEHLER: {args.device} nicht in {args.registry}")

    print(f"# fuzz_maintenance {args.phase} -> {args.device} @ "
          f"wss://{args.host}:{args.port}/ws\n")

    # single: Phasen, die eine fertige Session bekommen; multi: Phasen,
    # die ihre Verbindungen selbst auf- und abbauen.
    single = {"values": phase_values, "commands": phase_commands,
              "parallel": phase_parallel, "websim": phase_websim}
    multi = {"protocol": phase_protocol, "sessions": phase_sessions,
             "flood": phase_flood}

    # Fuehrt eine Phase aus und oeffnet fuer single-Phasen vorher genau
    # eine Session, die danach wieder geschlossen wird.
    async def run_phase(name):
        if name in single:
            async with Conn(args.host, args.port, device) as c:
                await single[name](c)
        else:
            await multi[name](args.host, args.port, device)

    order = (["values", "commands", "protocol", "parallel", "sessions",
              "websim", "flood"] if args.phase == "all" else [args.phase])
    for i, name in enumerate(order):
        if i > 0:
            # Der lokale Server hat nur 2 Slots; nach dem Schliessen einer
            # Session braucht das Geraet einen Moment, den Slot freizugeben,
            # sonst kollidiert die naechste Phase (v. a. P5 mit 2 Slots) mit
            # dem Slot-Limit. Die Mehrsession-Phase bekommt mehr Luft.
            await asyncio.sleep(10 if name == "sessions" else 4)
        await run_phase(name)
        print()

    print(f"== {PASS} ok, {FAIL} FAIL ==")
    return 1 if FAIL else 0


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
