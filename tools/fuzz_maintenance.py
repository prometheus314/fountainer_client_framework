#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
"""fuzz_maintenance.py — adversarial test campaign against the LOCAL Fountain
server of a devkit (port 4443). Builds on fountain_proto (DeviceSession), i.e.
the Fountain SERVER role, exactly like local_maintenance_client.py.

HARD SAFETY LOCK: runs ONLY against device_id 'esp32-441bf6cef784' and NEVER against
192.168.1.51 (production pump). Immediate abort on violation.

Phases (subcommands):
  values    P1  dp_write value fuzzing (out-of-range/type/too long/NaN/Inf)
  commands  P2  command fuzzing (unknown, missing/wrong fields)
  protocol  P3  broken frames, oversize, wrong MAC/kid/replay
  parallel  P4  concurrent requests on ONE session (asyncio.gather)
  sessions  P5  two parallel sessions write overlapping values (concurrency)
  websim    P6  web UI request pattern (config snapshot + log poller + write)
  flood     P7  rate-limit flood (many requests quickly)
  all           P1..P7 one after another

Note: the local server has only 2 concurrent slots. After dense alternating
load, TLS sockets that were just closed linger briefly; the multi-session
phase (P5) needs BOTH slots at the same time. For a clean 'all' run, freshly
reset the device beforehand; individual phases run at any time. No slot leak
(every close frees the slot) — pure TLS teardown latency against the 2-slot
limit.
"""
import argparse
import asyncio
import json
import ssl
import sys
from pathlib import Path

import websockets

ROOT = Path(__file__).resolve().parent
# fountain_proto lives in the server repo (sibling folder) — used only as a library.
SERVER = ROOT.parent.parent / "fountainer_server"
sys.path.insert(0, str(SERVER))
from fountain_proto import auth                         # noqa: E402
from fountain_proto.devices import DeviceRegistry       # noqa: E402
from fountain_proto.envelope import build_message       # noqa: E402
from fountain_proto.session import DeviceSession        # noqa: E402

# Testbed PKI (CA and client certificate of the service tool).
CA = SERVER.parent / "DO_NOT_COMMIT" / "CA"
# Safety lock: these hosts are never contacted, and only this device_id is
# permitted as a target (checked in main()).
FORBIDDEN_HOSTS = {"192.168.1.51"}
ALLOWED_DEVICE = "esp32-441bf6cef784"

# RW datapoints: type + (min, max, constraint-safe valid value). The valid
# value respects the device's cross-field constraints (Min<Max etc.) once
# the baseline below has been seeded. The device is authoritative.
RW_NUM = {
    "Fon_Min_Pressure":   ("f32", 0.0, 10.0, 1.5),
    "Fon_Max_Pressure":   ("f32", 0.0, 10.0, 7.0),
    "Fon_Min_On_Time":    ("u16", 0, 65535, 30),
    "Fon_Max_On_Time":    ("u16", 10, 65535, 240),
    "Fon_Report_Interval":("u16", 1, 3600, 60),
    "Fon_Sensor_Offset":  ("i16", -5000, 5000, 0),
    "Fon_Event_Label":    ("u8", 0, 7, 3),        # VOLATILE, no NVS
    "Fon_Fault_Ack":      ("u8", 0, 1, 0),        # VOLATILE
}

# Consistent starting base (satisfies all cross-field constraints) so that
# the single-field "valid" writes do not fail on neighbouring constraints.
BASELINE = {
    "Fon_Alert_Low_Pressure": 0.2, "Fon_Min_Pressure": 1.0,
    "Fon_Max_Pressure": 8.0, "Fon_Alert_High_Pressure": 9.5,
    "Fon_Min_On_Time": 20, "Fon_Dry_Run_Detect_Time": 30, "Fon_Max_On_Time": 300,
}
RW_STR = ["Network_SSID"]      # STR RW (DP_STR_MAX = 64)
RW_BOOL = ["Fon_Pressure_Manual"]

# Counters of all individual checks of the campaign (determine the exit code).
PASS, FAIL = 0, 0


# Evaluates one check: prints the result line and increments PASS or FAIL.
# Does not abort the campaign on a failure.
def check(cond, label):
    global PASS, FAIL
    if cond:
        PASS += 1; print(f"  ok   {label}")
    else:
        FAIL += 1; print(f"  FAIL {label}")


# The local server has a token bucket (capacity 20, refill 5/s). For
# validation tests (which need a response) stay below this rate:
# ~4/s + timeout-robust. (The deliberate flood is P7.)
PACE = 0.25


# Paced dp_write: waits PACE so that the device's rate limit does not kick
# in. A timeout is not raised but returned as the pseudo result
# {"status": "timeout"} — the check then fails.
async def dpw(s, dp):
    await asyncio.sleep(PACE)
    try:
        return await s.dp_write(dp)
    except asyncio.TimeoutError:
        return {"status": "timeout"}


# Paced command with arbitrary extra fields (kw); timeout as in dpw()
# returned as {"status": "timeout"}.
async def cmd(s, name, **kw):
    await asyncio.sleep(PACE)
    try:
        return await s.command(name, **kw)
    except asyncio.TimeoutError:
        return {"status": "timeout"}


# Paced dp_read; on timeout an empty {"dp": {}} comes back so that callers
# can access ["dp"] without a special case.
async def dpr(s, names):
    await asyncio.sleep(PACE)
    try:
        return await s.dp_read(names)
    except asyncio.TimeoutError:
        return {"dp": {}}


# TLS client context for mTLS: verifies the device certificate against the
# testbed CA and identifies itself with the certificate service-tool-01.
# Hostname verification is off because the device is addressed by IP.
def tls_context():
    c = ssl.create_default_context(ssl.Purpose.SERVER_AUTH,
                                   cafile=str(CA / "root" / "certs" / "ca.crt.pem"))
    c.check_hostname = False
    c.load_cert_chain(str(CA / "clients" / "service-tool-01.crt"),
                      str(CA / "clients" / "service-tool-01.key"))
    return c


# Receive loop of a connection: passes every JSON frame on to the
# DeviceSession (response correlation). Unparsable frames are skipped; the
# loop ends silently when the connection closes.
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
    """A connected Fountain session established via handshake."""
    # Only stores the target data; connecting happens in __aenter__.
    def __init__(self, host, port, device):
        self.host, self.port, self.device = host, port, device
        self.ws = self.sess = self.task = None

    # Sets up WSS + mTLS, performs the Fountain handshake in the server role
    # and starts the receive loop. Up to 5 attempts with a 3 s pause each;
    # then RuntimeError with the last error.
    async def __aenter__(self):
        uri = f"wss://{self.host}:{self.port}/ws"
        # The local server has only 2 slots; after dense alternating load,
        # TLS sockets that were just closed can linger briefly. Like a real
        # client with auto-reconnect: a few attempts with backoff.
        last = None
        for attempt in range(5):
            try:
                self.ws = await websockets.connect(
                    uri, subprotocols=["fountain"], ssl=tls_context(),
                    max_size=65536, open_timeout=15)
                self.sess = DeviceSession(self.ws, self.device)
                if not await self.sess.handshake():
                    raise RuntimeError("Fountain handshake failed")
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
        raise RuntimeError(f"connection failed after retries: {last}")

    # Cancel the receive loop and close the WebSocket so that the device
    # frees the slot again. Exceptions from the with block are not
    # suppressed.
    async def __aexit__(self, *exc):
        if self.task:
            self.task.cancel()
        if self.ws:
            await self.ws.close()

    # Send a raw (self-signed) s2c control message — for P3 tampering.
    # Bypasses the DeviceSession: the caller chooses seq itself (replay),
    # and tamper may falsify the fully signed message before sending.
    # No response is awaited.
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
# P1 — dp_write value fuzzing
# ---------------------------------------------------------------------------
# Tests the value validation of dp_write on one session. Expected: valid
# values -> "applied"; values above max / below min, wrong JSON type,
# "inf" as a string, overlong string, unknown or read-only datapoint ->
# "rejected"; an integral float (10.0) for an integer datapoint ->
# "applied". Finally atomicity: a batch with one valid and one invalid
# value is discarded completely; the valid datapoint verifiably (read
# before/after) keeps its old value.
async def phase_values(conn):
    print("P1 dp_write value fuzzing:")
    s = conn.sess
    # Seed a consistent baseline (one atomic batch).
    rb = await dpw(s, BASELINE)
    check(rb.get("status") == "applied", "baseline (consistent constraints) -> applied")
    for name, (typ, lo, hi, valid) in RW_NUM.items():
        r = await dpw(s, {name: valid})
        check(r.get("status") == "applied", f"{name}={valid} -> applied")
        # above max
        r = await dpw(s, {name: hi + 1})
        check(r.get("status") == "rejected", f"{name}={hi+1} (>max) -> rejected")
        # below min (only where meaningful)
        if lo != 0 or typ == "i16":
            r = await dpw(s, {name: lo - 1})
            check(r.get("status") == "rejected", f"{name}={lo-1} (<min) -> rejected")
        # wrong type (string for a number)
        r = await dpw(s, {name: "not-a-number"})
        check(r.get("status") == "rejected", f"{name}='str' -> rejected (type)")
    # Inf as a string -> type_mismatch
    r = await dpw(s, {"Fon_Sensor_Scale": "inf"})
    check(r.get("status") == "rejected", "Fon_Sensor_Scale='inf' -> rejected")
    # integral float 10.0 (DeviceSession casts to int) -> applied
    r = await dpw(s, {"Fon_Report_Interval": 10.0})
    check(r.get("status") == "applied", "Fon_Report_Interval=10.0 -> applied")
    # overlong string
    for name in RW_STR:
        r = await dpw(s, {name: "x" * 200})
        check(r.get("status") == "rejected", f"{name}=200 characters -> rejected (too_long)")
        r = await dpw(s, {name: "TestNet"})
        check(r.get("status") == "applied", f"{name}='TestNet' -> applied")
    # Bool
    for name in RW_BOOL:
        r = await dpw(s, {name: True})
        check(r.get("status") == "applied", f"{name}=true -> applied")
        r = await dpw(s, {name: 5})
        check(r.get("status") == "rejected", f"{name}=5 -> rejected (type)")
    # unknown datapoint
    r = await dpw(s, {"Does_Not_Exist": 1})
    check(r.get("status") == "rejected", "unknown DP -> rejected")
    # read-only
    r = await dpw(s, {"Fon_Current_State": 2})
    check(r.get("status") == "rejected", "write RO DP -> rejected")
    # mixed batch (valid+invalid) -> everything discarded
    before = (await dpr(s, ["Fon_Report_Interval"]))["dp"].get("Fon_Report_Interval")
    r = await dpw(s, {"Fon_Report_Interval": 55, "Fon_Max_On_Time": 1})
    after = (await dpr(s, ["Fon_Report_Interval"]))["dp"].get("Fon_Report_Interval")
    check(r.get("status") == "rejected" and before == after,
          "mixed batch -> rejected, atomic (nothing committed)")


# ---------------------------------------------------------------------------
# P2 — command fuzzing
# ---------------------------------------------------------------------------
# Tests the validation of command on one session. Expected: set_state with
# a valid target -> "applied"; unknown target state, missing target_state
# and unknown command -> "rejected". For turn_on_duration (normal and
# absurdly large value) a defined response suffices (applied or rejected,
# no timeout); a rejection of the normal value must not be
# unknown_command. Finally set_state Auto is sent again (safe final state,
# unchecked).
async def phase_commands(conn):
    print("P2 command fuzzing:")
    s = conn.sess
    r = await cmd(s, "set_state", target_state="Auto")
    check(r.get("status") == "applied", "set_state Auto -> applied")
    r = await cmd(s, "set_state", target_state="Nonsense")
    check(r.get("status") == "rejected", "set_state Nonsense -> rejected")
    r = await cmd(s, "set_state")  # without target_state
    check(r.get("status") == "rejected", "set_state without target -> rejected")
    r = await cmd(s, "voellig_unbekannt")
    check(r.get("status") == "rejected", "unknown command -> rejected")
    # turn_on_duration: with a latched pump fault the pump logic refuses
    # manual switch-on (safety) -> rejected/not_permitted. Without a fault
    # -> applied. Both are a defined, correct response.
    r = await cmd(s, "turn_on_duration", duration_steps=4)
    check(r.get("status") in ("applied", "rejected"),
          f"turn_on_duration 4 -> defined response ({r.get('status')}"
          f"/{r.get('error','')})")
    if r.get("status") == "rejected":
        check(r.get("error") != "unknown_command",
              "known command NOT reported as unknown_command")
    r = await cmd(s, "turn_on_duration", duration_steps=10**9)
    check(r.get("status") in ("applied", "rejected"),
          "turn_on_duration huge -> defined response")
    # safe final state
    await cmd(s, "set_state", target_state="Auto")


# ---------------------------------------------------------------------------
# P3 — protocol/transport fuzzing (fresh session each time, the device must
#      remain stable)
# ---------------------------------------------------------------------------
# Tests robustness against broken frames, each case on a fresh session:
# (a) four non-JSON frames — the device is expected to close the session
# after 3 strikes; (b) a frame > 4096 bytes — a close because of the frame
# limit is expected; (c) control frames with a wrong MAC, wrong kid and a
# repeated seq — they are expected to be discarded while the session keeps
# answering dp_read; (d) a binary frame — it is expected to be ignored.
# (a) and (b) fail if the device does not close the session within 5 s.
async def phase_protocol(host, port, device):
    print("P3 protocol/transport fuzzing:")

    # (a) broken JSON: 3 strikes -> close. Device still reachable afterwards.
    async with Conn(host, port, device) as c:
        closed = False
        try:
            for _ in range(4):
                await c.ws.send("this is not json {{{")
                await asyncio.sleep(0.2)
            # After 3 strikes the device closes the session.
            await asyncio.wait_for(c.ws.wait_closed(), timeout=5)
            closed = True
        except websockets.ConnectionClosed:
            closed = True   # already closed while sending
        except asyncio.TimeoutError:
            closed = False  # device left the session open
        check(closed, "broken JSON -> session closed (no crash)")

    # (b) oversize > 4096 -> frame limit -> close.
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
        check(closed, "oversize >4096 -> close (no crash)")

    # (c) wrong MAC / kid / replay on a valid session.
    async with Conn(host, port, device) as c:
        # valid seq=1
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 2}}, seq=1)
        # wrong MAC seq=2
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 3}}, seq=2,
                                tamper=lambda m: m["auth"].update(mac="AAAA" + m["auth"]["mac"][4:]))
        # wrong kid seq=3
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 4}}, seq=3,
                                tamper=lambda m: m["auth"].update(kid="99"))
        # replay: seq=1 again
        await c.send_signed_raw("dp_write", {"dp": {"Fon_Event_Label": 5}}, seq=1)
        await asyncio.sleep(0.5)
        # Session must still be alive + answer a valid request.
        r = await c.sess.dp_read([])
        check(isinstance(r.get("dp"), dict) and len(r["dp"]) > 0,
              "after MAC/kid/replay garbage: session stable, dp_read ok")

    # (d) binary frame -> ignored.
    async with Conn(host, port, device) as c:
        try:
            await c.ws.send(b"\x00\x01\x02\x03")
            await asyncio.sleep(0.3)
            r = await c.sess.dp_read([])
            check(len(r.get("dp", {})) > 0, "binary frame ignored, session ok")
        except Exception:
            check(False, "binary frame: session unexpectedly dead")


# ---------------------------------------------------------------------------
# P4 — concurrent requests on ONE session
# ---------------------------------------------------------------------------
# Tests the response correlation for five requests issued concurrently
# (dp_read, 2x dp_write, command, log_read) on one session. Expected:
# every request gets its own response, none ends with an exception
# (timeout, wrong assignment); status fields are only "applied" or
# "rejected" (otherwise AssertionError, which aborts the campaign).
async def phase_parallel(conn):
    print("P4 parallel requests (one session):")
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
    check(ok, "5 concurrent requests correctly correlated (no exceptions)")
    statuses_ok = all(r.get("status") in (None, "applied", "rejected")
                      for r in results if isinstance(r, dict))
    check(statuses_ok, "all responses carry a valid status")


# ---------------------------------------------------------------------------
# P5 — two parallel sessions, overlapping constrained writes
# ---------------------------------------------------------------------------
# Tests cross-field validation under concurrency: two simultaneous sessions
# each write contradictory values 24 times, A to Fon_Min_Pressure, B to
# Fon_Max_Pressure. Expected: the device rejects every write that would
# result in Min >= Max, so that Min < Max always holds in five subsequent
# reads, and both sessions remain usable. How many writes are accepted is
# not specified (output only).
async def phase_sessions(host, port, device):
    print("P5 concurrency of two sessions (cross-field constraint):")
    async with Conn(host, port, device) as a, Conn(host, port, device) as b:
        # Starting base: Min<Max with headroom.
        await a.sess.dp_write({"Fon_Alert_Low_Pressure": 0.2,
                               "Fon_Min_Pressure": 1.0, "Fon_Max_Pressure": 8.0,
                               "Fon_Alert_High_Pressure": 9.5})

        applied = {"a": 0, "b": 0}

        # Writes the values one after another to one datapoint and counts
        # the accepted writes under tag; errors are skipped.
        async def hammer(tag, conn, key, values):
            # Paced below the rate limit (5/s per session).
            for v in values:
                await asyncio.sleep(0.2)
                try:
                    r = await conn.sess.dp_write({key: v})
                    if r.get("status") == "applied":
                        applied[tag] += 1
                except Exception:
                    pass

        # Overlapping, partly contradictory values on Min/Max: some can only
        # pass if the other one happens to "fit" at that moment — exactly
        # the pattern that would have produced Min>=Max without the TOCTOU fix.
        mins = [1.0, 4.5, 2.0, 5.5, 3.0, 6.5, 2.5, 5.0] * 3
        maxs = [7.0, 2.5, 6.0, 3.5, 5.0, 2.2, 6.5, 3.0] * 3
        await asyncio.gather(
            hammer("a", a, "Fon_Min_Pressure", mins),
            hammer("b", b, "Fon_Max_Pressure", maxs),
        )
        print(f"  (applied: A={applied['a']}, B={applied['b']} of {len(mins)} each)")
        # Check the final state for consistency (several snapshots).
        worst_ok = True
        for _ in range(5):
            dp = (await a.sess.dp_read(["Fon_Min_Pressure",
                                        "Fon_Max_Pressure"]))["dp"]
            if not (dp["Fon_Min_Pressure"] < dp["Fon_Max_Pressure"]):
                worst_ok = False
            await asyncio.sleep(0.2)
        check(worst_ok, "final state ALWAYS consistent: Min < Max (no race)")
        # Both sessions still alive.
        r = await b.sess.dp_read([])
        check(len(r.get("dp", {})) > 0, "second session still ok after concurrency")


# ---------------------------------------------------------------------------
# P6 — web UI request pattern
# ---------------------------------------------------------------------------
# Datapoints that the web UI queries in one named dp_read when the
# configuration page is opened.
CONFIG_SNAPSHOT_NAMES = [
    "Network_DHCP", "Network_IP_Address", "Network_Subnetmask",
    "Network_Gateway", "Network_Server", "Network_Server_Port", "Network_SSID",
    "Device_SW_Version", "Device_HW_Version", "Device_Serial_Number",
    "Device_Build_Version",
]


# Replays the web UI's request pattern on one session: named config
# snapshot, three rounds of log polling via next_seq and, in the middle, a
# user click (set_state Auto, dp_write). Expected: the snapshot returns a dp
# object, the log polling runs through without errors, command and dp_write
# are "applied".
async def phase_websim(conn):
    print("P6 web server request simulation:")
    s = conn.sess
    snap = await s.dp_read(CONFIG_SNAPSHOT_NAMES)
    check(isinstance(snap.get("dp"), dict), "config snapshot (named dp_read) ok")
    # Log poller (a few rounds)
    last = 0
    got = 0
    for _ in range(3):
        lb = await s.log_read(last, max_records=32)
        recs = lb.get("records", [])
        got += len(recs)
        last = lb.get("next_seq", last)
        await asyncio.sleep(0.5)
    check(isinstance(last, int), f"log poller ok ({got} records)")
    # Click in the middle: set_state + dp_write
    r = await s.command("set_state", target_state="Auto")
    check(r.get("status") == "applied", "UI click set_state Auto -> applied")
    r = await s.dp_write({"Fon_Report_Interval": 15})
    check(r.get("status") == "applied", "UI dp_write -> applied + readback"
          if r.get("readback") else "UI dp_write -> applied")


# ---------------------------------------------------------------------------
# P7 — flood / rate limit
# ---------------------------------------------------------------------------
# Tests the rate limit: 200 unsigned dp_read without a pause on one
# session; the responses are not evaluated. Expected: the device survives
# the flood (whether it closes the session in the process does not matter
# and is only logged) and afterwards accepts a new session that answers
# dp_read. Only this second check can fail.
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
        check(True, f"flood of 200 requests survived (closed={closed}, no crash)")
    # Device still reachable afterwards?
    await asyncio.sleep(1.0)
    async with Conn(host, port, device) as c:
        r = await c.sess.dp_read([])
        check(len(r.get("dp", {})) > 0, "device still reachable after flood")


# ---------------------------------------------------------------------------
# Entry point: check arguments, enforce the safety lock (blocked host or
# foreign device_id -> immediate abort), load the device data from the
# registry and run the selected phase(s). Returns 1 as soon as at least
# one check has failed, otherwise 0.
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

    # HARD SAFETY LOCK
    if args.host in FORBIDDEN_HOSTS:
        sys.exit(f"ABORT: host {args.host} is blocked (production pump).")
    if args.device != ALLOWED_DEVICE:
        sys.exit(f"ABORT: only {ALLOWED_DEVICE} allowed (not {args.device}).")

    device = DeviceRegistry.from_json(args.registry).get(args.device)
    if device is None:
        sys.exit(f"ERROR: {args.device} not in {args.registry}")

    print(f"# fuzz_maintenance {args.phase} -> {args.device} @ "
          f"wss://{args.host}:{args.port}/ws\n")

    # single: phases that are handed a ready session; multi: phases that
    # set up and tear down their connections themselves.
    single = {"values": phase_values, "commands": phase_commands,
              "parallel": phase_parallel, "websim": phase_websim}
    multi = {"protocol": phase_protocol, "sessions": phase_sessions,
             "flood": phase_flood}

    # Runs one phase and, for single phases, opens exactly one session
    # beforehand, which is closed again afterwards.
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
            # The local server has only 2 slots; after a session is closed
            # the device needs a moment to free the slot, otherwise the next
            # phase (especially P5 with 2 slots) collides with the slot
            # limit. The multi-session phase gets more headroom.
            await asyncio.sleep(10 if name == "sessions" else 4)
        await run_phase(name)
        print()

    print(f"== {PASS} ok, {FAIL} FAIL ==")
    return 1 if FAIL else 0


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
