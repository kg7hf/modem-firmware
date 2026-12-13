#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the board's ALE1 v1.0 station endpoint from the PC, the way
modem-terminal's remote ALE provider connects (ALE1 wire reference,
modem-terminal docs/AI/design/modem.terminal.remote-ale-wire.md):

    python services/ale_station/tools/ale1_probe.py PC_LINK_PORT

It drives DTR low then high, waits for TransportReady, sends Hello, then
runs every operation the endpoint implements and checks each answer.  With
--settings it validates, durably applies (writing the board's saved record)
and reads back a test Settings record; run it again after a reset to see
the board load it.  With --scan it enables receive and scans that record's
group on the radio (the RT1170 radio simulator on the bench), holds,
resumes and stops, then checks loss policy 3 across a Detach and
ResumeAfterControllerLoss.  With --lease it also leaves the session without
heartbeats and checks that the endpoint revokes it.  Needs pyserial.
"""

import argparse
import struct
import sys
import time

import serial

MAGIC = b"ALE1"
HEADER = struct.Struct("<4sBBBBHHIQQQ")  # 40 bytes
REQUEST, RESULT, EVENT, READY = 1, 2, 3, 4
PHASES = {1: "accepted", 2: "rejected", 3: "completed", 4: "failed", 5: "cancelled", 6: "unknown"}
STATUSES = {0: "ok", 1: "invalid", 2: "unsupported", 3: "busy", 4: "stale", 5: "unavailable", 6: "incompatible",
            7: "persistence_failure", 8: "transport_failure", 9: "station_failure", 10: "unknown_outcome",
            11: "denied", 12: "limit", 13: "cancelled", 14: "cursor_reset_required", 15: "controller_lost"}

failures = 0


def check(condition, what):
    global failures
    print(("  ok    " if condition else "  FAIL  ") + what)
    if not condition:
        failures += 1


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, n):
        if self.at + n > len(self.data):
            raise ValueError("short payload")
        chunk = self.data[self.at:self.at + n]
        self.at += n
        return chunk

    def u8(self): return self.take(1)[0]
    def u16(self): return struct.unpack("<H", self.take(2))[0]
    def u32(self): return struct.unpack("<I", self.take(4))[0]
    def u64(self): return struct.unpack("<Q", self.take(8))[0]
    def i64(self): return struct.unpack("<q", self.take(8))[0]
    def b(self): return self.take(self.u16())
    def t(self): return self.b().decode("utf-8")
    def o(self): return self.u8() == 1
    def done(self): return self.at == len(self.data)

    def outcome(self):
        phase, status = self.u8(), self.u16()
        scope = [self.u64() for _ in range(5)]
        saved, diag = self.u64(), self.t()
        self.errors = []
        for _ in range(self.u8()):
            field = self.u16()
            element = self.t() if self.o() else None
            member = self.u8() if self.o() else None
            self.errors.append((field, element, member, STATUSES.get(self.u16())))
        return PHASES.get(phase, phase), STATUSES.get(status, status), scope, saved, diag


class Link:
    def __init__(self, port):
        # Both control lines low until reset() (pyserial raises them on open
        # unless told before it), as modem-terminal's WinSerialPort does.
        self.port = serial.Serial()
        self.port.port = port
        self.port.baudrate = 115200
        self.port.timeout = 0.05
        self.port.dtr = False
        self.port.rts = False
        self.port.open()
        self.rx = b""
        self.session = 0
        self.boot = 0
        self.next_id = 1

    def reset(self):
        """The transport-reset handshake: DTR and RTS low, purge, DTR and RTS
        high.  RTS mirrors DTR for UART stations without a DTR wire (the
        SK-AM64's CP2105: the PC's RTS is the SoC's CTS); CDC stations
        ignore RTS."""
        self.port.dtr = False
        self.port.rts = False
        time.sleep(0.1)
        self.port.reset_input_buffer()
        self.port.reset_output_buffer()
        self.rx = b""
        self.port.dtr = True
        self.port.rts = True

    def frame(self, timeout=2.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if len(self.rx) >= 40:
                magic, major, minor, kind, flags, op, reserved, length, session, ident, boot = HEADER.unpack(self.rx[:40])
                if magic != MAGIC or (major, minor) != (1, 0) or flags or reserved:
                    raise ValueError(f"bad header {self.rx[:40].hex()}")
                if len(self.rx) >= 40 + length:
                    payload, self.rx = self.rx[40:40 + length], self.rx[40 + length:]
                    return kind, op, session, ident, boot, payload
            self.rx += self.port.read(4096)
        return None

    def send(self, op, payload=b"", ident=None, session=None, boot=None):
        ident = self.next_id if ident is None else ident
        self.next_id = max(self.next_id, ident + 1)
        header = HEADER.pack(MAGIC, 1, 0, REQUEST, 0, op, 0, len(payload),
                             self.session if session is None else session, ident,
                             self.boot if boot is None else boot)
        self.port.write(header + payload)
        return ident

    def result(self, ident, timeout=2.0):
        """The next result for ident, skipping TransportReady repeats."""
        while True:
            got = self.frame(timeout)
            if got is None:
                return None
            kind, op, session, rid, boot, payload = got
            if kind == RESULT and rid == ident:
                return op, session, payload

    def call(self, op, payload=b"", **kw):
        ident = self.send(op, payload, **kw)
        got = self.result(ident)
        if got is None:
            return None, None
        r = Reader(got[2])
        return r.outcome(), r

    def heartbeat(self):
        out, _ = self.call(0x0002)
        return out


def zero_scope():
    return bytes(40)


def text(value):
    data = value.encode("utf-8")
    return struct.pack("<H", len(data)) + data


# The parked TX frequency the test record carries (--park), or None.
PARK_HZ = None


# --sound needs a record that lets its channels transmit and its group sound;
# without it the record is receive-only, so nothing the probe applies can key.
TX_ALLOWED = False


BAND_NAMES = {14_109_000: "20 m", 7_102_000: "40 m", 10_145_500: "30 m"}
FIRST_HZ = 14_109_000


def settings_record(first_hz=None, loss_policy=3, park_hz=None):
    """A small Settings (section 5): three channels, one scan group, and the
    parked TX frequency given (default: --park).  Receive-only unless
    TX_ALLOWED (each channel's tx_allowed, the group's tx and sounding).
    The first channel (default: --first) is the one a hold lands on; another
    HFN channel moves to the front, any other frequency replaces ch1's."""
    park_hz = PARK_HZ if park_hz is None else park_hz
    first_hz = FIRST_HZ if first_hz is None else first_hz
    tx = b"\x01" if TX_ALLOWED else b"\x00"
    frequencies = list(BAND_NAMES)
    if first_hz in frequencies:
        frequencies.remove(first_hz)
        frequencies.insert(0, first_hz)
    else:
        frequencies[0] = first_hz
    channels = [(f"ch{i + 1}", BAND_NAMES.get(hz, f"{hz / 1e6:g} MHz"), hz) for i, hz in enumerate(frequencies)]
    out = struct.pack("<H", 1) + text("bench") + text("Bench station") + text("TEST1")
    out += bytes([len(channels)])
    for ident, name, hz in channels:
        out += text(ident) + text(name) + struct.pack("<Q", hz) + tx
    out += bytes([1]) + text("scan1") + text("All channels") + bytes([3, 0, 1, 2]) + struct.pack("<I", 2000) + tx + tx
    out += b"\x01\x00"      # selected group 0
    out += (b"\x01" + struct.pack("<Q", park_hz)) if park_hz else b"\x00"  # parked TX frequency
    out += struct.pack("<II", 10, 10) + b"\x00\x00" + bytes([loss_policy])
    return out


def settings_test(link, scope_tokens):
    """Validate, durably apply and read back the probe's Settings record."""
    epoch, active = scope_tokens[0], scope_tokens[2]
    record = settings_record()

    out, r = link.call(0x0010, b"\x00")
    if out[0] == "completed":
        revision, data = r.u64(), r.data[r.at:]
        same = data == record
        print(f"        active settings: revision {revision}, {len(data)} bytes{' (the probe' + chr(39) + 's record)' if same else ''}")
    else:
        print(f"        active settings: none ({out[1]})")

    bad = settings_record(first_hz=60_000_000)
    out, r = link.call(0x0011, scope(epoch, 0, active) + bad)
    check(out[0] == "rejected" and out[1] == "invalid" and any(e[0] == 8 and e[1] == "ch1" for e in r.errors),
          f"ValidateSettings: 60 MHz rejected, field errors {r.errors}")

    out, r = link.call(0x0011, scope(epoch, 0, active) + settings_record(park_hz=7_102_000))
    check(out[0] == "rejected" and out[1] == "invalid" and any(e[0] == 18 for e in r.errors),
          f"ValidateSettings: a park on a scanned channel (7.102 MHz) rejected, field errors {r.errors}")

    out, _ = link.call(0x0011, scope(epoch, 0, active) + record)
    check(out[0] == "completed", "ValidateSettings: the good record is valid" + (f" (park {PARK_HZ} Hz)" if PARK_HZ else ""))

    out, _ = link.call(0x0011, scope(epoch, 0, active + 7) + record)
    check(out[0] == "rejected" and out[1] == "stale", "ValidateSettings: a wrong active revision is stale")

    ident = link.send(0x0012, scope(epoch, 0, active) + b"\x01" + record)
    start = time.monotonic()
    first = link.result(ident)
    second = link.result(ident, timeout=5.0)
    elapsed = time.monotonic() - start
    o1 = Reader(first[2]).outcome() if first else None
    r2 = Reader(second[2]) if second else None
    o2 = r2.outcome() if r2 else None
    check(o1 is not None and o1[0] == "accepted" and o2 is not None and o2[0] == "completed",
          f"ApplySettings(durable): accepted, then completed in {elapsed * 1000:.0f} ms" + (f" ({o2[0]}/{o2[1]}: {o2[4]})" if o2 and o2[0] != "completed" else ""))
    if not o2 or o2[0] != "completed":
        return
    new_active, saved = o2[2][2], o2[3]
    check(new_active > active and saved == new_active, f"active revision {active} -> {new_active}, saved {saved}")

    for selector, name in ((0, "active"), (1, "saved")):
        out, r = link.call(0x0010, bytes([selector]))
        ok = out[0] == "completed" and r.u64() == new_active and r.data[r.at:] == record
        check(ok, f"ReadSettings({name}): revision {new_active}, the same bytes")

    out, r = link.call(0x0003, struct.pack("<Q", 0))
    r.o()
    r.u64()
    [r.u64() for _ in range(5)]
    snap_saved = r.u64()
    check(out[0] == "completed" and snap_saved == new_active, f"Snapshot: saved revision {snap_saved}")


INHIBITS = {0: "none", 1: "permission_off", 5: "output_not_ready", 7: "controller_loss", 8: "policy_unconfigured",
            9: "save_failed_disable", 12: "busy"}


def saved_tx_preference(link):
    """The saved record's TX preference: the third byte from its end."""
    out, r = link.call(0x0010, b"\x01")
    if out[0] != "completed":
        return None
    r.u64()
    data = r.data[r.at:]
    return data[-3] if len(data) >= 3 else None


def tx_test(link):
    """SetTransmitEnabled: on (saved; effective once the transmitter is ready,
    otherwise held), again (a no-op), then off."""
    s = snapshot(link)
    if s is None:
        check(False, "Snapshot for the TX test")
        return
    E, A = s["scope"][0], s["scope"][2]
    if A == 0:
        out = mutation(link, 0x0022, scope(E, 0, 0) + b"\x01")
        check(out[0] == "rejected" and out[1] == "unavailable", f"no settings: SetTransmitEnabled(true) rejected/unavailable: '{out[4]}'")
        return

    out, _ = link.call(0x0022, scope(E, 0, A + 7) + b"\x01")
    check(out[0] == "rejected" and out[1] == "stale", "SetTransmitEnabled(true) with a wrong active revision is stale")

    start = time.monotonic()
    out = mutation(link, 0x0022, scope(E, 0, A) + b"\x01")
    elapsed = time.monotonic() - start
    check(out is not None and out[0] == "completed",
          f"SetTransmitEnabled(true): completed in {elapsed * 1000:.0f} ms" + (f" ({out[0]}/{out[1]}: {out[4]})" if out and out[0] != "completed" else ""))
    s = snapshot(link)
    on_revision = s["scope"][2]
    held = INHIBITS.get(s["inhibit"], s["inhibit"])
    # With the transmitter ready nothing holds TX; without one it is held until the output runs.
    gate = (s["tx_effective"] and s["inhibit"] == 0) if s["tx_readiness"] == 2 else (not s["tx_effective"] and s["inhibit"] in (5, 7))
    check(s["tx_preference"] and gate and s["saved"] == on_revision > A and s["persistence"] == 0,
          f"Snapshot: permission on, effective {'yes' if s['tx_effective'] else 'no'} (tx readiness {s['tx_readiness']}), "
          f"held by {held}; active and saved revision {A} -> {on_revision}")
    check(s["actions"].get((0x0022, 0)) == (True, 0) and s["actions"].get((0x0022, 1)) == (True, 0), "TX enable and disable both available")
    check(saved_tx_preference(link) == 1, "ReadSettings(saved): TX preference on")

    out = mutation(link, 0x0022, scope(E, 0, on_revision) + b"\x01")
    s = snapshot(link)
    check(out[0] == "completed" and s["scope"][2] == on_revision, "SetTransmitEnabled(true) again: completed, no new revision")

    out = mutation(link, 0x0022, zero_scope() + b"\x00")
    s = snapshot(link)
    off_revision = s["scope"][2]
    check(out[0] == "completed" and not s["tx_preference"] and s["inhibit"] in (1, 7) and s["saved"] == off_revision > on_revision,
          f"SetTransmitEnabled(false): completed; permission off, held by {INHIBITS.get(s['inhibit'], s['inhibit'])}, revision {off_revision}")
    check(saved_tx_preference(link) == 0, "ReadSettings(saved): TX preference off")


def receive_test(link, seconds):
    """Hold the group's first confirmed channel and receive for a while: the radio's
    audio reaches A7-0 and what it decodes comes back as reception events. (A tune
    starts the RT1170 radio simulator's selected WAV playing as receive audio.)"""
    s = snapshot(link)
    E, A = s["scope"][0], s["scope"][2]
    out = mutation(link, 0x0029, scope(E, 0, A))
    check(out is not None and out[0] == "completed", "ResumeAfterControllerLoss completed (clears an earlier session's hold)")
    s = snapshot(link)
    E, C = s["scope"][0], s["scope"][1]
    _, cursor = read_events(link)
    first = (s["source_frames"], s["source_gaps"], s["observation_drops"])
    out = mutation(link, 0x0020, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(true) completed")
    out = mutation(link, 0x0021, scope(E, C) + b"\x00")
    check(out is not None and out[0] == "completed", "Scan(start) completed")
    end = time.monotonic() + 8.0
    while time.monotonic() < end and snapshot(link)["scan"] != "scanning":
        link.heartbeat()
        time.sleep(0.05)
    out = mutation(link, 0x0021, scope(E, C) + b"\x01")
    held = snapshot(link)["confirmed_hz"]
    check(out is not None and out[0] == "completed", f"Scan(hold) completed: receiving on {held} Hz")
    keep_alive(link, seconds)
    s = snapshot(link)
    frames, gaps, drops = s["source_frames"] - first[0], s["source_gaps"] - first[1], s["observation_drops"] - first[2]
    check(frames > 0 and drops == 0, f"radio audio reached A7-0: {frames} samples in {seconds:.0f} s ({frames / max(seconds, 1) / 1000:.1f} k/s), "
                                     f"{gaps} gaps and {drops} drops meanwhile ({s['source_gaps']} and {s['observation_drops']} since boot)")
    events, _ = read_events(link, cursor[1])
    heard = [e for e in (events or []) if e["kind"] == 1]
    check(all(e["well_formed"] for e in heard), f"{len(heard)} reception event(s), well formed")
    for e in heard:
        b = e["body"]
        q = f", {b['quality'][0]}/48 vote disagreements over {b['quality'][1]} words" if b["quality"] else ""
        snr = f", SNR {b['snr'][0]:.1f} dB" if b["snr"] else ""
        print(f"        heard {b['kind']}: {b['conclusion']} from {b['origin']!r} to {b['destination']!r} on {b['confirmed_hz']} Hz,"
              f" flags 0x{b['flags']:02x}, {len(b['raw_words'])} words{q}{snr}")
    out = mutation(link, 0x0021, scope(E, snapshot(link)["scope"][1]) + b"\x03")
    check(out is not None and out[0] == "completed", "Scan(stop) completed")
    out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(false) completed")
    return heard


def wait_result(link, ident, seconds):
    """ident's terminal Outcome (past accepted), heartbeating every 0.8 s meanwhile."""
    end = time.monotonic() + seconds
    next_beat = 0.0
    while time.monotonic() < end:
        now = time.monotonic()
        if now >= next_beat:
            link.send(0x0002)
            next_beat = now + 0.8
        got = link.frame(timeout=0.1)
        if got is None:
            continue
        kind, op, session, rid, boot, payload = got
        if kind == RESULT and rid == ident:
            out = Reader(payload).outcome()
            if out[0] != "accepted":
                return out
    return None


def sound_test(link):
    """Hold a confirmed channel and send a TWAS, then a TIS sounding; each completes
    once it has played and the radio is back in receive."""
    s = snapshot(link)
    E, A = s["scope"][0], s["scope"][2]
    if A == 0 or s["group"] is None:
        check(False, "the active record has a selected group (run with --settings)")
        return
    out = mutation(link, 0x0029, scope(E, 0, A))
    check(out is not None and out[0] == "completed", "ResumeAfterControllerLoss completed (clears an earlier session's hold)")

    was_permitted = s["tx_preference"]
    if not was_permitted:
        out = mutation(link, 0x0022, scope(E, 0, A) + b"\x01")
        check(out is not None and out[0] == "completed", "SetTransmitEnabled(true) for the test")
    s = snapshot(link)
    E, C, A = s["scope"][0], s["scope"][1], s["scope"][2]
    print(f"        tx readiness {s['tx_readiness']} (2 ready), inhibit {INHIBITS.get(s['inhibit'], s['inhibit'])}")
    check(s["tx_readiness"] == 2, "TX ready: the A7's renderer is up and the radio's audio OUT runs")

    out = mutation(link, 0x0023, scope(E, C, 0, s["scope"][3]) + b"\x00")
    check(out is not None and out[0] == "rejected", f"Sound with no held channel rejected ({out[1]}: '{out[4]}')" if out else "Sound with no held channel rejected")

    out = mutation(link, 0x0020, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(true) completed")
    out = mutation(link, 0x0021, scope(E, C) + b"\x00")
    check(out is not None and out[0] == "completed", "Scan(start) completed")
    end = time.monotonic() + 8.0
    while time.monotonic() < end and snapshot(link)["scan"] != "scanning":
        link.heartbeat()
        time.sleep(0.05)
    out = mutation(link, 0x0021, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "Scan(hold) completed")
    s = snapshot(link)
    E, C, H, held = s["scope"][0], s["scope"][1], s["scope"][3], s["confirmed_hz"]
    check(s["scan"] == "manual_hold" and held is not None, f"holding {held} Hz, generation {H}")
    check(s["actions"].get((0x0023, 0)) == (True, 0) and s["actions"].get((0x0023, 1)) == (True, 0), "Sound TWAS and TIS available")

    out = mutation(link, 0x0023, scope(E, C, 0, H + 1) + b"\x00")
    check(out is not None and out[0] == "rejected" and out[1] == "stale", "Sound with a wrong channel generation is stale")

    for kind, name in ((0, "TWAS"), (1, "TIS")):
        start = time.monotonic()
        ident = link.send(0x0023, scope(E, C, 0, H) + bytes([kind]))
        out = wait_result(link, ident, 90.0)
        elapsed = time.monotonic() - start
        check(out is not None and out[0] == "completed",
              f"Sound {name}: completed in {elapsed:.1f} s" + (f" ({out[0]}/{out[1]}: {out[4]})" if out and out[0] != "completed" else ""))
        s = snapshot(link)
        check(s["scan"] == "manual_hold" and s["confirmed_hz"] == held and s["rx_readiness"] == 2,
              f"after the {name} sounding: still holding {s['confirmed_hz']} Hz, receive ready")
        link.heartbeat()

    out = mutation(link, 0x0021, scope(E, C) + b"\x03")
    check(out is not None and out[0] == "completed", "Scan(stop) completed")
    out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(false) completed")
    if not was_permitted:
        out = mutation(link, 0x0022, zero_scope() + b"\x00")
        check(out is not None and out[0] == "completed", "SetTransmitEnabled(false): TX permission back off")


def scope(e, c, a=0, h=0, l=0):
    return struct.pack("<QQQQQ", e, c, a, h, l)


SCAN_PHASES = {0: "stopped", 1: "tuning", 2: "settling", 3: "scanning", 4: "signal_hold", 5: "manual_hold", 6: "faulted"}
RECEIVE_PHASES = {0: "stopped", 1: "starting", 2: "receiving", 3: "stopping", 4: "faulted"}


def opt(r, read):
    return read() if r.o() else None


def snapshot(link):
    """GetSnapshot(0), decoded (section 8)."""
    out, r = link.call(0x0003, struct.pack("<Q", 0))
    if out is None or out[0] != "completed" or not r.o():
        return None
    s = {"revision": r.u64(), "scope": [r.u64() for _ in range(5)], "saved": r.u64(),
         "receive": RECEIVE_PHASES.get(r.u8()), "scan": SCAN_PHASES.get(r.u8()), "link": r.u8(), "message": r.u8()}
    s["channel"] = opt(r, r.u8)
    s["group"] = opt(r, r.u8)
    s["peer"] = r.t()
    s["exchange"] = opt(r, r.u64)
    s["requested_hz"] = opt(r, r.u64)
    s["confirmed_hz"] = opt(r, r.u64)
    s["tx_preference"], s["tx_effective"], s["inhibit"] = r.o(), r.o(), r.u16()
    s["rx_readiness"], s["tx_readiness"], s["cleanup"], s["hold"] = r.u8(), r.u8(), r.u8(), r.u8()
    s["persistence"], s["active_policy"], s["saved_policy"] = r.u8(), r.u8(), r.u8()
    s["peer_lqa"] = None
    if r.o():  # peer LQA
        s["peer_lqa"] = {"requested": r.o(), "ber": opt(r, r.u8), "sinad": opt(r, r.u8), "multipath": opt(r, r.u8)}
    s["pending"] = [(r.u64(), r.u64(), r.u16(), r.u8()) for _ in range(r.u8())]
    s["event_next"], s["event_first"], s["event_dropped"] = r.u64(), r.u64(), r.u64()
    s["source_frames"], s["source_gaps"], s["observation_drops"] = r.u64(), r.u64(), r.u64()
    actions = [(r.u16(), r.u8(), r.o(), r.u16()) for _ in range(r.u8())]
    s["actions"] = {(op, var): (avail, reason) for op, var, avail, reason in actions}
    s["diagnostic"] = r.t()
    r.u64()
    if r.o():  # UTC mapping
        r.u64(), r.u64(), r.i64(), opt(r, r.u32), opt(r, r.u32), r.u64(), r.u8()
    s["well_formed"] = r.done()
    return s


OBSERVATIONS = {0: "sounding", 1: "call", 2: "partial_frame", 3: "discontinuity"}
CONCLUSIONS = {0: "none", 1: "TIS", 2: "TWAS", 3: "FROM"}


def reception_body(e):
    """A Reception (section 9)."""
    b = {"kind": OBSERVATIONS.get(e.u8()), "own": e.t(), "origin": e.t(), "destination": e.t(), "channel": e.t(),
         "declared_hz": opt(e, e.u64), "confirmed_hz": opt(e, e.u64), "conclusion": CONCLUSIONS.get(e.u8()), "flags": e.u16()}
    b["first_sample"] = (e.u64(), e.u64()) if e.o() else None
    b["raw_words"] = [e.u32() for _ in range(e.u8())]
    b["raw_words_omitted"] = e.u32()
    commands = []
    for _ in range(e.u8()):
        c = {"kind": e.u8(), "raw_word": e.u32(), "valid": e.o(), "text": e.t()}
        if e.o():
            c["lqa"] = {"requested": e.o(), "ber": opt(e, e.u8), "sinad": opt(e, e.u8), "multipath": opt(e, e.u8)}
        commands.append(c)
    b["commands"] = commands
    b["quality"] = (e.u8(), e.u32()) if e.o() else None
    b["snr"] = (struct.unpack("<d", e.take(8))[0], e.u32(), e.u32()) if e.o() else None
    return b


def read_events(link, cursor=0):
    """Every retained event from cursor on (section 9): (events, (first, next, lost))."""
    events, lost_total, first, nxt = [], 0, 0, cursor
    while True:
        out, r = link.call(0x0030, struct.pack("<QQB", link.boot, cursor, 3))
        if out is None or out[0] != "completed":
            return None, out
        first, nxt, lost, more = r.u64(), r.u64(), r.u64(), r.o()
        lost_total += lost
        for _ in range(r.u8()):
            e = Reader(r.b())
            ev = {"kind": e.u16(), "boot": e.u64(), "sequence": e.u64(), "epoch": e.u64(), "input": e.u64(),
                  "generation": e.u64()}
            ev["sample"] = (e.u64(), e.u64()) if e.o() else None
            ev["monotonic_us"], ev["basis"] = e.u64(), e.u8()
            opt(e, e.u32)
            ev["utc_ms"] = None
            if e.o():
                ev["utc_ms"] = e.i64()
                e.u8(), e.u64(), opt(e, e.u32)
            ev["source"] = e.u8()
            if ev["kind"] == 1:
                ev["body"] = reception_body(e)
            elif ev["kind"] == 3:
                ev["body"] = {"exchange": e.u64(), "epoch": e.u64(), "origin": ("ours", "incoming")[min(e.u8(), 1)],
                              "old": LINK_PHASES.get(e.u8()), "new": LINK_PHASES.get(e.u8()), "peer": e.t(), "own": e.t(),
                              "hz": opt(e, e.u64), "lqa_requested": e.o(), "local_ber": opt(e, e.u8),
                              "cause": LINK_CAUSES.get(e.u8()), "terminal": e.o(), "status": STATUSES.get(e.u16()),
                              "diagnostic": e.t()}
            elif ev["kind"] == 5:
                ev["body"] = {"reception": e.u64(), "exchange": e.u64(), "epoch": e.u64(), "peer": e.t(),
                              "requested": e.o(), "ber": opt(e, e.u8), "sinad": opt(e, e.u8), "multipath": opt(e, e.u8)}
            elif ev["kind"] == 6:
                ev["body"] = {"active": e.u64(), "saved": e.u64(), "active_policy": e.u8(), "saved_policy": e.u8(),
                              "persistence": e.u8()}
            elif ev["kind"] == 7:
                ev["body"] = {"severity": e.u8(), "status": STATUSES.get(e.u16()), "inhibit": e.u16(),
                              "diagnostic": e.t()}
            ev["well_formed"] = e.done()
            events.append(ev)
        cursor = nxt
        if not more:
            return events, (first, nxt, lost_total)


def mutation(link, op, payload):
    """A mutating request: its terminal Outcome after accepted, or its rejection."""
    ident = link.send(op, payload)
    got = link.result(ident)
    if got is None:
        return None
    first = Reader(got[2]).outcome()
    if first[0] != "accepted":
        return first
    got = link.result(ident)
    return Reader(got[2]).outcome() if got else None


def keep_alive(link, seconds, watch=None, period=0.25):
    """Heartbeat every 0.8 s for seconds, passing a Snapshot to watch every period."""
    end = time.monotonic() + seconds
    next_beat = 0.0
    while time.monotonic() < end:
        now = time.monotonic()
        if now >= next_beat:
            link.heartbeat()
            next_beat = now + 0.8
        if watch is not None:
            s = snapshot(link)
            if s is not None:
                watch(s)
        time.sleep(period)


def scan_test(link):
    """Receive and scan the probe record's group, hold, resume, stop; then loss policy 3."""
    s = snapshot(link)
    check(s is not None and s["well_formed"], "Snapshot decodes completely")
    E, A = s["scope"][0], s["scope"][2]
    if s["active_policy"] == 0 or s["group"] is None:
        check(False, "the active record has a loss policy and a selected group (run with --settings)")
        return
    print(f"        rx readiness {s['rx_readiness']} (2 ready), hold {s['hold']}, '{s['diagnostic']}'")

    out = mutation(link, 0x0029, scope(E, 0, A))
    check(out is not None and out[0] == "completed", "ResumeAfterControllerLoss completed (clears an earlier session's hold)")
    C = snapshot(link)["scope"][1]

    out = mutation(link, 0x0020, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(true) completed")
    s = snapshot(link)
    check(s["receive"] == "receiving", f"Snapshot: receive {s['receive']}")
    if s["rx_readiness"] != 2:
        check(False, "the radio has confirmed receive (is the RT1170 radio simulator on the DK1's USB host?)")
        return

    out = mutation(link, 0x0021, scope(E, C + 5) + b"\x00")
    check(out is not None and out[0] == "rejected" and out[1] == "stale", "Scan(start) with a wrong command scope is stale")

    out = mutation(link, 0x0021, scope(E, C) + b"\x00")
    check(out is not None and out[0] == "completed",
          "Scan(start) completed" + (f" ({out[1]}: {out[4]})" if out and out[0] != "completed" else ""))
    if out is None or out[0] != "completed":
        return

    expected = [14_109_000, 7_102_000, 10_145_500]
    seen, generations, phases = [], [], set()

    def watch(snap):
        phases.add(snap["scan"])
        hz = snap["confirmed_hz"]
        if hz is not None and (not seen or seen[-1] != hz):
            seen.append(hz)
            generations.append(snap["scope"][3])
            print(f"        {time.strftime('%H:%M:%S')} on {hz} Hz (channel {snap['channel']}, generation {snap['scope'][3]})")

    # Sampled every 50 ms: a tune is a few CI-V exchanges, often shorter
    # than the default period, and the check below needs to see one.
    keep_alive(link, 7.0, watch, period=0.05)
    if not seen:
        s = snapshot(link)
        check(False, f"no channel confirmed: scan {s['scan']}, '{s['diagnostic']}'")
        events, _ = read_events(link, 0)
        faults = [e for e in (events or []) if e["kind"] == 7 and e["body"]["severity"] == 2]
        check(bool(faults), "the fault is published as a health event" +
              (f": '{faults[-1]['body']['diagnostic']}'" if faults else ""))
        out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
        check(out is not None and out[0] == "completed", "SetReceiveEnabled(false) completed (the faulted scan is idle)")
        loss_test(link, E, C, A, scanning=False)
        return

    cycle = (expected * 3)[:len(seen)]
    check(len(seen) >= 3 and seen == cycle, f"scanned the group in order at its 2 s dwell: {seen}")
    check(all(b > a for a, b in zip(generations, generations[1:])), f"each confirmed channel advances the generation: {generations}")
    check("tuning" in phases and "scanning" in phases, f"scan phases seen: {sorted(phases)}")

    out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
    check(out is not None and out[0] == "rejected" and out[1] == "busy", "SetReceiveEnabled(false) while scanning is busy")
    out = mutation(link, 0x0012, scope(E, 0, A) + b"\x00" + settings_record())
    check(out is not None and out[0] == "rejected" and out[1] == "busy", "ApplySettings while scanning is busy")

    while snapshot(link)["scan"] != "scanning":
        time.sleep(0.05)
    out = mutation(link, 0x0021, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "Scan(hold) completed")
    held_scope = out[2]
    s = snapshot(link)
    held = s["confirmed_hz"]
    check(s["scan"] == "manual_hold" and held_scope[3] == s["scope"][3] and held_scope[1] == C + 1,
          f"holding {held} Hz; the result's Scope has generation {held_scope[3]}, command scope {held_scope[1]}")
    stayed = []
    keep_alive(link, 3.0, lambda snap: stayed.append(snap["confirmed_hz"]))
    check(set(stayed) == {held}, "3 s later it is still on the held channel")

    out = mutation(link, 0x0021, scope(E, C) + b"\x02")
    check(out is not None and out[0] == "rejected" and out[1] == "stale", "Scan(resume) with the pre-hold command scope is stale")
    C = held_scope[1]
    out = mutation(link, 0x0021, scope(E, C) + b"\x02")
    check(out is not None and out[0] == "completed", "Scan(resume) completed")
    C = out[2][1]
    moved = []
    keep_alive(link, 3.0, lambda snap: moved.append(snap["confirmed_hz"]))
    check(any(hz not in (None, held) for hz in moved), "after resume the scan moves on")

    out = mutation(link, 0x0021, scope(E, C) + b"\x03")
    check(out is not None and out[0] == "completed", "Scan(stop) completed")
    s = snapshot(link)
    check(s["scan"] == "stopped" and s["receive"] == "receiving", f"Snapshot: scan {s['scan']}, receive {s['receive']}")

    loss_test(link, E, C, A, scanning=True)


def loss_test(link, E, C, A, scanning):
    """Loss policy 3: something running, then Detach; the hold, then ResumeAfterControllerLoss."""
    if scanning:
        out = mutation(link, 0x0021, scope(E, C) + b"\x00")
        check(out is not None and out[0] == "completed", "Scan(start) again, for the loss test")
    else:
        out = mutation(link, 0x0020, scope(E, C) + b"\x01")
        check(out is not None and out[0] == "completed", "SetReceiveEnabled(true), for the loss test")
    keep_alive(link, 1.0)
    first_event = snapshot(link)["event_next"]
    out, _ = link.call(0x0005)
    check(out is not None and out[0] == "completed", "Detach completed")

    handshake(link)
    s = snapshot(link)
    check(s["scan"] == "stopped" and s["receive"] == "stopped" and s["hold"] == 3,
          f"after the loss: scan {s['scan']}, receive {s['receive']}, hold {s['hold']} (3 is controller_stop)")
    E, C, A = s["scope"][0], s["scope"][1], s["scope"][2]
    out = mutation(link, 0x0021, scope(E, C) + b"\x00")
    check(out is not None and out[0] == "rejected" and out[1] == "unavailable",
          f"Scan(start) under the hold is unavailable: '{out[4] if out else ''}'")
    events, _ = read_events(link, first_event)
    lost = [e for e in (events or []) if e["kind"] == 7 and e["body"]["status"] == "controller_lost"]
    check(bool(lost), "a health event reports the loss" + (f": '{lost[0]['body']['diagnostic']}'" if lost else ""))

    out = mutation(link, 0x0029, scope(E, 0, A))
    check(out is not None and out[0] == "completed", "ResumeAfterControllerLoss completed")
    s = snapshot(link)
    resumed_scan = s["scan"] in ("tuning", "scanning") if scanning else s["scan"] == "stopped"
    check(s["hold"] == 0 and s["receive"] == "receiving" and resumed_scan,
          f"resumed what was running: scan {s['scan']}, receive {s['receive']}, hold {s['hold']}")

    out = mutation(link, 0x0028, zero_scope())
    check(out is not None and out[0] == "completed", "StopAle completed")
    s = snapshot(link)
    check(s["scan"] == "stopped" and s["receive"] == "stopped", f"after StopAle: scan {s['scan']}, receive {s['receive']}")


LINK_PHASES = {0: "idle", 1: "calling", 2: "waiting_response", 3: "responding", 4: "waiting_ack", 5: "linked", 6: "retiring",
               7: "faulted"}
LINK_CAUSES = {0: "progress", 1: "completed", 2: "operator_stop", 3: "controller_loss", 4: "protocol_timeout", 5: "device_fault",
               6: "peer_closed", 7: "local_unlink"}


def call_test(link, peer, directed_lqa, hold_seconds):
    """Hold the group's first channel and call peer (a real transmission: the radio keys). Completed means
    linked; the link transitions and any LQA report follow as events. Then Unlink, and stop."""
    s = snapshot(link)
    E, A = s["scope"][0], s["scope"][2]
    mutation(link, 0x0029, scope(E, 0, A))  # clears an earlier session's loss hold
    s = snapshot(link)
    E, C = s["scope"][0], s["scope"][1]
    _, cursor = read_events(link)
    out = mutation(link, 0x0020, scope(E, C) + b"\x01")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(true) completed")
    out = mutation(link, 0x0021, scope(E, C) + b"\x00")
    check(out is not None and out[0] == "completed", "Scan(start) completed")
    end = time.monotonic() + 8.0
    while time.monotonic() < end and snapshot(link)["scan"] not in ("scanning", "signal_hold"):
        link.heartbeat()
        time.sleep(0.05)
    out = mutation(link, 0x0021, scope(E, snapshot(link)["scope"][1]) + b"\x01")
    s = snapshot(link)
    check(out is not None and out[0] == "completed", f"Scan(hold) completed: on {s['confirmed_hz']} Hz")
    avail = s["actions"].get((0x0024, 1 if directed_lqa else 0))
    print(f"        TX effective {s['tx_effective']} (inhibit {s['inhibit']}); Call available {avail}")
    E, C, H = s["scope"][0], s["scope"][1], s["scope"][3]
    ident = link.send(0x0024, scope(E, C, 0, H) + text(peer) + (b"\x01" if directed_lqa else b"\x00"))
    got = link.result(ident)
    first = Reader(got[2]).outcome() if got else None
    check(first is not None and first[0] == "accepted", f"Call({peer}{', directed LQA' if directed_lqa else ''}) accepted" +
          (f": {first[0]}/{first[1]} '{first[4]}'" if first and first[0] != "accepted" else ""))
    final = None
    if first and first[0] == "accepted":
        # wait_result, not heartbeat() and result(): heartbeat() waits for its own result
        # and drops every other frame, so a Call result arriving meanwhile was lost.
        final = wait_result(link, ident, 120.0)
        check(final is not None and final[0] == "completed",
              "Call completed: linked" if final and final[0] == "completed" else f"Call ended: {final}")
    s = snapshot(link)
    print(f"        link {LINK_PHASES.get(s['link'])}, peer '{s['peer']}', exchange {s['exchange']}, peer LQA {s['peer_lqa']}")
    if s["link"] == 5:
        keep_alive(link, hold_seconds)
        s = snapshot(link)
        E, C, L = s["scope"][0], s["scope"][1], s["scope"][4]
        # Unlink completes once the termination has been transmitted, which takes longer
        # than mutation()'s 2 s; a Scan(stop) sent before then cuts the termination short.
        ident = link.send(0x0027, scope(E, C, 0, 0, L))
        got = link.result(ident)
        out = Reader(got[2]).outcome() if got else None
        if out is not None and out[0] == "accepted":
            out = wait_result(link, ident, 60.0)
        check(out is not None and out[0] == "completed", "Unlink completed: termination sent" + (f" ({out})" if not out or out[0] != "completed" else ""))
    events, _ = read_events(link, cursor[1])
    for e in (events or []):
        if e["kind"] in (3, 5):
            print(f"        event {e['sequence']} kind {e['kind']}: {e['body']}")
    out = mutation(link, 0x0021, scope(E, snapshot(link)["scope"][1]) + b"\x03")
    check(out is not None and out[0] == "completed", "Scan(stop) completed")
    out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
    check(out is not None and out[0] == "completed", "SetReceiveEnabled(false) completed")


RADIO_MODELS = {"auto": 0, "ic9100": 1, "ft817": 2, "simulator": 3}
BINDING_STATES = {0: "none", 1: "waiting", 2: "bound", 3: "refused"}
RADIO_STATES = {0: "disabled", 1: "disconnected", 2: "preparing", 3: "transmitting", 4: "restoring", 5: "receive",
                6: "fault", 7: "unknown"}


def radio_setup(r):
    model, baud, stop, ptt = r.u16(), r.u32(), r.u8(), r.u8()
    civ = opt(r, r.u8)
    return {"model": model, "baud": baud, "stop_bits": stop, "ptt": ptt, "civ_address": civ, "use_tuner": r.o(),
            "audio_path": r.u8()}


def read_radio(link):
    """ReadRadio: (catalog, saved record or None, binding, apply available, inhibit), or None."""
    out, r = link.call(0x0040)
    if out is None or out[0] != "completed":
        return None
    catalog = []
    for _ in range(r.u8()):
        model, name, protocol = r.u16(), r.t(), r.u8()
        bauds = [r.u32() for _ in range(r.u8())]
        default_baud, stop_bits, default_stop, ptt = r.u32(), r.u8(), r.u8(), r.u8()
        civ = opt(r, r.u8)
        catalog.append({"model": model, "name": name, "protocol": protocol, "bauds": bauds, "default_baud": default_baud,
                        "stop_bits": stop_bits, "default_stop_bits": default_stop, "ptt": ptt, "civ_address": civ,
                        "tuner": r.o(), "audio_paths": r.u8(), "usb_auto": r.o()})
    saved = None
    if r.o():
        saved = (r.u64(), radio_setup(r))
    binding = {"state": BINDING_STATES.get(r.u8(), "?"), "model": r.u16(), "vid": r.u16(), "pid": r.u16(), "port": r.u8(),
               "radio_state": RADIO_STATES.get(r.u8(), "?"), "reason": r.t()}
    available, inhibit = r.o(), r.u16()
    return (catalog, saved, binding, available, inhibit) if r.done() else None


def setup_payload(spec, catalog):
    """'auto', or 'MODEL[,baud[,stop_bits[,audio_path]]]' with the model's defaults for the rest."""
    parts = spec.split(",")
    number = RADIO_MODELS[parts[0]]
    if number == 0:
        return struct.pack("<HIBB", 0, 0, 0, 0) + b"\x00" + b"\x00" + b"\x00"
    m = next(c for c in catalog if c["model"] == number)
    baud = int(parts[1]) if len(parts) > 1 else m["default_baud"]
    stop = int(parts[2]) if len(parts) > 2 else m["default_stop_bits"]
    audio = int(parts[3]) if len(parts) > 3 else min(b for b in range(8) if m["audio_paths"] & (1 << b))
    civ = b"\x01" + bytes([m["civ_address"]]) if m["civ_address"] is not None else b"\x00"
    return struct.pack("<HIBB", number, baud, stop, 0) + civ + (b"\x01" if m["tuner"] else b"\x00") + bytes([audio])


def show_radio(info):
    catalog, saved, binding, available, inhibit = info
    for m in catalog:
        print(f"        model {m['model']} {m['name']}: protocol {m['protocol']}, bauds {m['bauds']} (default {m['default_baud']}),"
              f" stop bits {m['stop_bits']:#x}, CI-V {m['civ_address']}, tuner {m['tuner']}, audio {m['audio_paths']:#x},"
              f" automatic {m['usb_auto']}")
    print(f"        saved: " + (f"revision {saved[0]} {saved[1]}" if saved else "none (automatic)"))
    b = binding
    print(f"        binding: {b['state']}, model {b['model']}, {b['vid']:04x}:{b['pid']:04x} port {b['port']},"
          f" radio {b['radio_state']}" + (f", '{b['reason']}'" if b["reason"] else "") +
          f"; apply {'available' if available else f'inhibited ({inhibit})'}")


def radio_test(link, apply_spec):
    """ReadRadio, then (with apply_spec) ApplyRadio and the rebinding."""
    info = read_radio(link)
    check(info is not None, "ReadRadio completed, RadioInfo well formed")
    if info is None:
        return
    show_radio(info)
    catalog = info[0]
    check([m["model"] for m in catalog] == sorted(m["model"] for m in catalog) and all(m["model"] != 0 for m in catalog),
          "catalog in model order, no model 0")
    E = snapshot(link)["scope"][0]
    bad = struct.pack("<HIBB", 2, 1234, 2, 0) + b"\x00\x00\x01"
    out, r = link.call(0x0041, scope(E, 0) + bad)
    check(out is not None and out[0] == "rejected" and out[1] == "invalid" and any(f[0] == 28 for f in r.errors),
          "ApplyRadio with an FT-817 baud of 1234 rejected/invalid, field 28 (radio.baud)")
    # Never while receiving: the radio cannot change under the station.
    s = snapshot(link)
    E, A = s["scope"][0], s["scope"][2]
    mutation(link, 0x0029, scope(E, 0, A))  # clears an earlier session's loss hold
    s = snapshot(link)
    E, C = s["scope"][0], s["scope"][1]
    out = mutation(link, 0x0020, scope(E, C) + b"\x01")
    if out is not None and out[0] == "completed":
        info = read_radio(link)
        out = mutation(link, 0x0041, scope(E, 0) + setup_payload("auto", catalog))
        check(out is not None and out[0] == "rejected" and out[1] == "busy" and info is not None and not info[3] and info[4] == 12,
              "while receiving: ApplyRadio rejected/busy, RadioInfo shows apply inhibited (12 busy)")
        out = mutation(link, 0x0020, scope(E, 0) + b"\x00")
        check(out is not None and out[0] == "completed", "SetReceiveEnabled(false) completed")
    if not apply_spec:
        return
    out = mutation(link, 0x0041, scope(E, 0) + setup_payload(apply_spec, catalog))
    check(out is not None and out[0] == "completed", f"ApplyRadio({apply_spec}) completed" + (f": '{out[4]}'" if out and out[4] else ""))
    end = time.monotonic() + 10.0
    info = None
    while time.monotonic() < end:
        link.heartbeat()
        info = read_radio(link)
        if info and info[2]["state"] in ("bound", "refused") and info[2]["radio_state"] != "disconnected":
            break
        time.sleep(0.25)
    if info:
        show_radio(info)
    check(info is not None and info[1] is not None and info[1][1]["model"] == RADIO_MODELS[apply_spec.split(",")[0]],
          "ReadRadio shows the applied setup saved")


def handshake(link):
    link.reset()
    got = None
    while True:
        got = link.frame(2.0)
        if got is None or got[0] == READY:
            break
    check(got is not None and got[0] == READY and len(got[5]) == 8, "TransportReady after DTR low/high")
    if got is None:
        sys.exit("no TransportReady: is this the board's PC link?")
    epoch = struct.unpack("<Q", got[5])[0]
    link.boot = got[4]
    print(f"        boot {link.boot:#018x}, transport epoch {epoch}")

    link.session, link.next_id = 0, 1
    wanted = getattr(link, "max_minor", 1)  # 1.1 (the radio operations) unless asked for 1.0
    hello = struct.pack("<QBBBB", epoch, 1, 0, 1, wanted) + struct.pack("<H", 1) + b"\x01" + struct.pack("<H", 10) + b"ale1_probe"
    ident = link.send(0x0001, hello, session=0, boot=0)
    got = link.result(ident)
    check(got is not None, "Hello answered")
    op, session, payload = got
    r = Reader(payload)
    phase, status, sc, saved, diag = r.outcome()
    check(phase == "completed" and status == "ok" and session != 0, f"Hello completed, session {session}")
    major, minor, echo = r.u8(), r.u8(), r.u64()
    device, firmware, core, station = r.b(), r.t(), r.t(), r.t()
    limits = [r.u8() for _ in range(5)]
    caps = [(r.u16(), r.u16()) for _ in range(r.u8())]
    features, kinds, hb, loss, pmax, emax, bmax, ccount, cms, ring = (r.u16(), r.u16(), r.u32(), r.u32(), r.u32(),
                                                                       r.u16(), r.u8(), r.u16(), r.u32(), r.u16())
    check(r.done() and (major, minor) == (1, wanted) and echo == epoch, f"HelloInfo well formed, ALE1 {major}.{minor}, epoch echoed")
    radio_ops = {0x0040, 0x0041} & {c[0] for c in caps}
    check(radio_ops == ({0x0040, 0x0041} if wanted >= 1 else set()) and [c[0] for c in caps] == sorted(c[0] for c in caps),
          "radio operations " + ("offered (1.1)" if wanted >= 1 else "not offered (1.0)") + ", capabilities sorted")
    link.minor = minor
    print(f"        device {device.hex()}, firmware '{firmware}', station '{station}'")
    print(f"        limits {limits}, {len(caps)} operations: {' '.join(f'{c[0]:04x}' for c in caps)}")
    print(f"        heartbeat {hb} ms, loss {loss} ms, payload {pmax}, ring {ring}")
    link.session = session


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("port", help="the board's PC link, e.g. PC_LINK_PORT")
    parser.add_argument("--lease", action="store_true", help="also check that a silent controller loses its session")
    parser.add_argument("--settings", action="store_true",
                        help="also validate, durably apply and read back a test Settings record (writes the board's card)")
    parser.add_argument("--tx", action="store_true",
                        help="also turn TX permission on and off (SetTransmitEnabled; writes the settings card)")
    parser.add_argument("--receive", type=float, metavar="SECONDS", default=0.0,
                        help="also receive for SECONDS (on the radio's current frequency) and show what A7-0 decoded")
    parser.add_argument("--first", type=int, metavar="HZ", default=14_109_000,
                        help="the test record's first channel, the one --receive and --sound hold (default 14109000;"
                             " 7102000 or 10145500 moves that HFN channel to the front)")
    parser.add_argument("--sound", action="store_true",
                        help="also hold a channel and send a TWAS and a TIS sounding (keys the radio; TX permission on for the test)")
    parser.add_argument("--scan", action="store_true",
                        help="also receive and scan the test record's group (needs the radio), then check loss policy 3")
    parser.add_argument("--radio", nargs="?", const="", metavar="SETUP",
                        help="also read the radio catalog, setup and binding (ALE1 1.1); with SETUP ('auto', or"
                             " 'ft817[,baud[,stop_bits[,audio_path]]]', 'ic9100', 'simulator') apply it (writes the card, rebinds the radio)")
    parser.add_argument("--ale1-10", action="store_true", help="say Hello as an ALE1 1.0 client (no radio operations)")
    parser.add_argument("--call", metavar="PEER", help="also hold the group's first channel and call PEER (KEYS THE RADIO), "
                        "stay linked --linked seconds, then Unlink")
    parser.add_argument("--lqa", action="store_true", help="with --call: a directed LQA request")
    parser.add_argument("--linked", type=float, default=5.0, metavar="SECONDS", help="with --call: how long to stay linked")
    parser.add_argument("--park", type=int, metavar="HZ",
                        help="the test record parks the TX VFO here while scanning (station feature bit 0)")
    args = parser.parse_args()
    global PARK_HZ, FIRST_HZ
    PARK_HZ = args.park
    FIRST_HZ = args.first

    link = Link(args.port)
    link.max_minor = 0 if args.ale1_10 else 1
    print("Handshake")
    handshake(link)

    print("Session")
    out = link.heartbeat()
    check(out is not None and out[0] == "completed", "Heartbeat completed")
    station_epoch, command_scope = out[2][0], out[2][1]

    t_id = link.send(0x0006)
    got = link.result(t_id)
    r = Reader(got[2])
    out = r.outcome()
    sample = r.u64()
    utc_revision = r.u64()  # ClockStatus: the UTC mapping is the station's, so it outlives sessions
    check(out[0] == "completed", f"GetTime completed: monotonic {sample} us, UTC revision {utc_revision}")

    unix_ms = int(time.time() * 1000)
    out, r = link.call(0x0007, struct.pack("<QQq", utc_revision, t_id, unix_ms) + b"\x01" + struct.pack("<I", 50) +
                       struct.pack("<I", 900_000))
    check(out is not None and out[0] == "accepted", "SetUtc accepted")
    got = link.frame()
    r = Reader(got[5]) if got else None
    out = r.outcome() if r else None
    revision = r.u64() if r else None
    check(out is not None and out[0] == "completed" and revision == utc_revision + 1 and r.o(),
          f"SetUtc completed: UTC revision {revision}, mapping installed")

    out, r = link.call(0x0003, struct.pack("<Q", 0))
    present = r.o()
    check(out[0] == "completed" and present, f"GetSnapshot(0) completed with a Snapshot ({len(r.data)} bytes)")
    snap_revision = r.u64()
    out, r = link.call(0x0003, struct.pack("<Q", snap_revision))
    check(out[0] == "completed" and not r.o(), f"GetSnapshot({snap_revision}) completed: unchanged")

    for selector, name in ((0, "active"), (1, "saved")):
        out, r = link.call(0x0010, bytes([selector]))
        present = out[0] == "completed"
        check(present or (out[0] == "rejected" and out[1] == "unavailable"),
              f"ReadSettings({name}): " + (f"revision {r.u64()}" if present else "none (rejected/unavailable)"))

    events, cursor = read_events(link)
    sequences = [e["sequence"] for e in events or []]
    check(events is not None and all(e["well_formed"] and e["boot"] == link.boot for e in events) and
          sequences == list(range(cursor[0], cursor[1])),
          f"ReadEvents: {len(sequences)} retained events, sequences {cursor[0]}..{cursor[1] - 1}, well formed")
    for e in (events or [])[-4:]:
        print(f"        event {e['sequence']} kind {e['kind']}: {e.get('body')}" + (" (UTC)" if e["utc_ms"] else ""))
    out, _ = link.call(0x0030, struct.pack("<QQB", link.boot ^ 1, 0, 3))
    check(out[0] == "rejected" and out[1] == "cursor_reset_required", "ReadEvents with another boot's cursor: cursor_reset_required")

    out, _ = link.call(0x0022, scope(station_epoch, 0) + b"\x00")
    check(out[0] == "rejected" and out[1] == "invalid", f"SetTransmitEnabled(false) with a nonzero Scope rejected/invalid: '{out[4]}'")
    out, _ = link.call(0x0023, scope(station_epoch, command_scope) + b"\x02")
    check(out[0] == "rejected" and out[1] == "invalid", "Sound with kind 2 rejected/invalid")

    stop_id = link.send(0x0028, zero_scope())
    first = link.result(stop_id)
    second = link.result(stop_id)
    check(first is not None and Reader(first[2]).outcome()[0] == "accepted" and second is not None and
          Reader(second[2]).outcome()[0] == "completed", "StopAle accepted, then completed")

    out, r = link.call(0x0004, struct.pack("<QQQ", link.boot, link.session, stop_id))
    r.u64(), r.u64(), r.u64()
    check(out[0] == "completed" and not r.o(), "GetRequestResult: not retained (the board keeps no outcomes)")

    if args.ale1_10:
        out, _ = link.call(0x0040)
        check(out[0] == "rejected" and out[1] == "unsupported", "ReadRadio in a 1.0 session rejected/unsupported")

    if args.radio is not None and not args.ale1_10:
        print("Radio")
        radio_test(link, args.radio)

    if args.call:
        print("Call")
        call_test(link, args.call, args.lqa, args.linked)

    global TX_ALLOWED
    TX_ALLOWED = args.sound

    if args.settings:
        print("Settings")
        out = link.heartbeat()
        settings_test(link, out[2])

    if args.tx:
        print("TX permission")
        tx_test(link)

    if args.sound:
        print("Sound")
        sound_test(link)

    if args.receive:
        print("Receive")
        receive_test(link, args.receive)

    if args.scan:
        print("Receive and scan")
        scan_test(link)

    ident = link.next_id - 1
    out, _ = link.call(0x0002, ident=ident)
    check(out[0] == "unknown" and out[1] == "unknown_outcome", "a reused request ID gets unknown")

    out, _ = link.call(0x0002, session=link.session + 1)
    check(out[0] == "rejected" and out[1] == "stale", "a request for another session is stale")

    out, _ = link.call(0x0005)
    check(out[0] == "completed", "Detach completed")
    out, _ = link.call(0x0002)
    check(out[0] == "rejected" and out[1] == "stale", "after Detach the old session is stale")

    if args.lease:
        print("Lease")
        handshake(link)
        time.sleep(3.6)
        out, _ = link.call(0x0002)
        check(out[0] == "rejected" and out[1] == "stale", "no heartbeat for 3.6 s: the session was revoked")

    link.port.dtr = False
    print(f"\n{'All checks passed' if failures == 0 else f'{failures} check(s) FAILED'}")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
