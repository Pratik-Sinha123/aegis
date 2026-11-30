#!/usr/bin/env python3
"""AEGIS G4 T7 — independent second-snapshot anchor validator.

Implements G4_ANCHOR_PROTOCOL.md v1.1 exactly (§3 chains, §4 corrected
Derivation A, §5 proof semantics, §7 offline procedure, §8 pseudocode,
§9 edge matrix, §10 continuation point). Shares NO code with the C++
implementation: own log parser, own strict frame parsing + validation,
own sequencing rules — the same discipline as independent_l2_ledger.py.

Procedure:
  1. Ledger pass: replay S/D and assert every V line and the F state
     (else LEDGER_MISMATCH).
  2. Identify applied history (chains), u_head, and the trailing anchor
     S_a / L2.
  3. Bridge: raw frames from D-count continuation point, with the
     boundary consistency assertion (raw/D lockstep).
  4. Derivation A (diff chain rooted per §4) and Derivation B (anchor
     chain) at the common boundary u_b.
  5. Exact level-for-level compare, zero tolerance.

Usage:
  anchor_validator.py <log> <trace> <final> <raw> \
      [--price-scale 8] [--qty-scale 8] [--symbol BTCUSDT] [--out report.json]

Exit code 0 iff verdict == PASS (exit 3 for INCONCLUSIVE, 1 for FAIL).
"""

import argparse
import json
import sys

MASK = (1 << 64) - 1
SYNCING, SYNCED, INVALID = 0, 1, 2
STATE_NAME = {SYNCING: "Syncing", SYNCED: "Synced", INVALID: "Invalid"}


class ValidationFailure(Exception):
    """Carrier for the §7 failure taxonomy."""

    def __init__(self, code, **kw):
        self.code = code
        self.kw = kw
        super().__init__(code)


# ----------------------------------------------------------------- book


class Book:
    """Venue L2 book: absolute quantity per price, qty 0 erases."""

    def __init__(self, min_price=1):
        self.min_price = min_price
        self.bids = {}
        self.asks = {}

    @staticmethod
    def _valid(levels, snapshot_mode):
        for px, q in levels:
            if px < 1 or q < 0:
                return False
            if snapshot_mode and q == 0:
                return False
        return True

    def apply_snapshot(self, bids, asks):
        if not self._valid(bids, True) or not self._valid(asks, True):
            return False
        self.bids = {px: q for px, q in bids}  # last duplicate wins
        self.asks = {px: q for px, q in asks}
        return True

    def apply_diff(self, bids, asks):
        if not self._valid(bids, False) or not self._valid(asks, False):
            return False
        for px, q in bids:
            if q == 0:
                self.bids.pop(px, None)
            else:
                self.bids[px] = q
        for px, q in asks:
            if q == 0:
                self.asks.pop(px, None)
            else:
                self.asks[px] = q
        return True

    def checksum(self):
        b = a = 0
        for px, q in self.bids.items():
            b = (b + px * q) & MASK
        for px, q in self.asks.items():
            a = (a + px * q) & MASK
        return b, a, len(self.bids), len(self.asks)

    def levels(self, side):
        d = self.bids if side == 0 else self.asks
        return sorted(d.items(), reverse=(side == 0))


# ------------------------------------------------------------- sequencer


class Sequencer:
    """Independent mirror of the frozen sequencing rules (SPEC v1.2 §4)."""

    def __init__(self, book, source):
        self.book = book
        self.source = source
        self.state = INVALID
        self.L = 0
        self.snaps = 0
        self.diffs = 0
        self.stale = 0
        self.resyncs = 0
        self.malformed = 0
        self.exhausted = 0
        self.fetched_ids = []  # (record_index, L) of every snapshot fetch

    def _resync(self):
        self.resyncs += 1
        rec, last_u, bids, asks = self.source.fetch()
        self.fetched_ids.append((rec, last_u))
        if not self.book.apply_snapshot(bids, asks):
            self.state = INVALID
            return False
        self.L = last_u
        self.state = SYNCING
        self.snaps += 1
        return True

    def start(self):
        rec, last_u, bids, asks = self.source.fetch()
        self.fetched_ids.append((rec, last_u))
        if not self.book.apply_snapshot(bids, asks):
            self.state = INVALID
            return
        self.L = last_u
        self.state = SYNCING
        self.snaps += 1

    def on_diff(self, U, u, bids, asks):
        if u < U:
            self.malformed += 1
            self._resync()
            return
        attempt = 0
        while True:
            if self.state == INVALID:
                self.stale += 1
                return
            if self.state == SYNCING:
                if u <= self.L:
                    self.stale += 1
                    return
                if U <= self.L + 1:
                    if not self.book.apply_diff(bids, asks):
                        self.malformed += 1
                        if attempt >= 1 or not self._resync():
                            if attempt >= 1:
                                self.exhausted += 1
                            return
                        attempt += 1
                        continue
                    self.L = u
                    self.state = SYNCED
                    self.diffs += 1
                    return
                if attempt >= 1 or not self._resync():
                    if attempt >= 1:
                        self.exhausted += 1
                    return
                attempt += 1
                continue
            # SYNCED
            if U <= self.L:
                self.stale += 1
                return
            if U == self.L + 1:
                if not self.book.apply_diff(bids, asks):
                    self.malformed += 1
                    if attempt >= 1 or not self._resync():
                        if attempt >= 1:
                            self.exhausted += 1
                        return
                    attempt += 1
                    continue
                self.L = u
                self.diffs += 1
                return
            if attempt >= 1 or not self._resync():
                if attempt >= 1:
                    self.exhausted += 1
                return
            attempt += 1
            continue


def v_fields(seq, header_line):
    b, a, nb, na = seq.book.checksum()
    return [str(header_line), str(seq.state), str(seq.L), str(seq.snaps),
            str(seq.diffs), str(seq.stale), str(seq.resyncs),
            str(seq.malformed), str(seq.exhausted), str(b), str(a),
            str(nb), str(na)]


# ----------------------------------------------------------- log parsing


class LogEvents:
    """Arrival-order S/D records with their B/A level lines."""

    def __init__(self, path):
        with open(path) as f:
            self.lines = [ln.rstrip("\n").rstrip("\r") for ln in f]
        self.idx = 0
        self.header_count = 0

    def peek_type(self):
        if self.idx >= len(self.lines):
            return None
        return self.lines[self.idx][0] if self.lines[self.idx] else None

    def next_event(self):
        if self.idx >= len(self.lines):
            raise ValidationFailure("LEDGER_MISMATCH",
                                    detail="log truncated")
        head = self.lines[self.idx].split("\t")
        self.header_count += 1
        rec = self.header_count
        tag = head[0]
        if tag == "S":
            L, nb, na = int(head[1]), int(head[2]), int(head[3])
            Uu = None
        elif tag == "D":
            nb, na = int(head[3]), int(head[4])
            L = None
            Uu = (int(head[1]), int(head[2]))
        else:
            raise ValidationFailure("LEDGER_MISMATCH",
                                    detail="unexpected log line %r" % self.lines[self.idx])
        self.idx += 1
        bids, asks = [], []
        for _ in range(nb + na):
            if self.idx >= len(self.lines):
                raise ValidationFailure("LEDGER_MISMATCH",
                                        detail="log truncated in level lines")
            t, px, q = self.lines[self.idx].split("\t")
            px, q = int(px), int(q)
            (bids if t == "B" else asks).append((px, q))
            self.idx += 1
        return ("S", rec, L, bids, asks) if tag == "S" else ("D", rec, Uu, bids, asks)

    def fetch(self):
        if self.peek_type() != "S":
            raise ValidationFailure(
                "LEDGER_MISMATCH",
                detail="model fetch expected S but next is %r" % self.peek_type())
        _, rec, L, bids, asks = self.next_event()
        return rec, L, bids, asks


# ---------------------------------------------------- raw frame parsing


def parse_decimal_scaled(s, scale):
    """Strict venue decimal -> scaled integer. Rejects exponent, sign,
    missing fraction digits beyond `scale`, empty parts."""
    if not isinstance(s, str) or not s:
        return None
    if "e" in s or "E" in s or "-" in s or "+" in s:
        return None
    parts = s.split(".")
    if len(parts) > 2:
        return None
    whole, frac = parts[0], (parts[1] if len(parts) == 2 else "")
    if whole == "" and frac == "":
        return None
    if not whole.isdigit() or (frac and not frac.isdigit()):
        return None
    if len(frac) > scale:
        return None
    value = int(whole or "0") * (10 ** scale) + int((frac + "0" * scale)[:scale])
    return value


def parse_raw_frame(line, symbol, pscale, qscale):
    """Strict depthUpdate parse: returns (U, u, bids, asks) or None.
    None = unparseable/invalid frame (the sentinel case / EC-10)."""
    try:
        obj = json.loads(line)
    except ValueError:
        return None
    if not isinstance(obj, dict):
        return None
    if obj.get("e") != "depthUpdate" or obj.get("s") != symbol:
        return None
    U, u = obj.get("U"), obj.get("u")
    if not isinstance(U, int) or not isinstance(u, int) or isinstance(U, bool):
        return None
    if U <= 0 or u < U:
        return None
    levels = []
    for key in ("b", "a"):
        arr = obj.get(key)
        if not isinstance(arr, list):
            return None
        out = []
        for el in arr:
            if (not isinstance(el, list) or len(el) != 2
                    or not isinstance(el[0], str) or not isinstance(el[1], str)):
                return None
            px = parse_decimal_scaled(el[0], pscale)
            q = parse_decimal_scaled(el[1], qscale)
            if px is None or q is None:
                return None
            out.append((px, q))
        levels.append(out)
    return U, u, levels[0], levels[1]


# ------------------------------------------------------------ chains


class Chain:
    """Root snapshot record index/id + applied events."""

    def __init__(self, root_rec, root_L, root_levels):
        self.root_rec = root_rec
        self.root_L = root_L
        self.root_levels = root_levels
        self.events = []  # (U, u, bids, asks) applied in order

    @property
    def end_u(self):
        return self.events[-1][1] if self.events else self.root_L


# ------------------------------------------------------------- validator


def ledger_pass(events, trace_path, final_path):
    """Steps 1–2 of §7: replay + assert every V line + F, collect chains,
    u_head, D records, applied diffs."""
    book = Book()
    seq = Sequencer(book, events)

    with open(trace_path) as f:
        trace_lines = [ln.rstrip("\n") for ln in f]
    trace_pos = 0

    def compare_v(header_line, where):
        nonlocal trace_pos
        if trace_pos >= len(trace_lines):
            raise ValidationFailure("LEDGER_MISMATCH",
                                    detail="trace shorter than model (%s)" % where)
        want = trace_lines[trace_pos].split("\t")
        got = v_fields(seq, header_line)
        if want != ["V"] + got:
            raise ValidationFailure(
                "LEDGER_MISMATCH",
                detail="V line %d (%s): expected %s got %s"
                      % (trace_pos + 1, where, "\t".join(want), "\t".join(got)))
        trace_pos += 1

    d_records = []          # (rec, U, u, bids, asks) — every D record
    chains = []             # applied-history chains (pre-anchor)
    snapshot_records = []    # (rec, L, bids, asks) in fetch order, anchor last
    chain_recs = set()       # record ids that already root a chain

    def new_chain(rec, L, bids, asks):
        ch = Chain(rec, L, (bids, asks))
        chains.append(ch)
        return ch

    if events.peek_type() != "S":
        raise ValidationFailure("LEDGER_MISMATCH", detail="log must begin with S")

    # start(): first S consumed.
    _, rec, L, bids, asks = events.next_event()
    snapshot_records.append((rec, L, bids, asks))
    seq.snaps += 1
    seq.L = L
    seq.state = SYNCING
    seq.fetched_ids.append((rec, L))
    if not book.apply_snapshot(bids, asks):
        raise ValidationFailure("LEDGER_MISMATCH", detail="S1 unappliable")
    chain_recs.add(rec)
    new_chain(rec, L, bids, asks)
    compare_v(1, "initial snapshot")

    while events.peek_type() == "D":
        _, rec, (U, u), bids, asks = events.next_event()
        d_records.append((rec, U, u, bids, asks))
        seq.on_diff(U, u, bids, asks)
        # Any fetch inside on_diff re-bases a chain (interior resync).
        if seq.fetched_ids and seq.fetched_ids[-1][0] not in chain_recs:
            frec, fl = seq.fetched_ids[-1]
            chain_recs.add(frec)
            _, _, fb, fa = events_snapshot_at(events, frec)
            new_chain(frec, fl, fb, fa)
        compare_v(rec, "event at log header #%d" % rec)

    # Trailing anchor: the final forced resync consumes the last S.
    anchor_rec, anchor_L, anchor_bids, anchor_asks = events.fetch()
    snapshot_records.append((anchor_rec, anchor_L, anchor_bids, anchor_asks))
    seq.resyncs += 1
    if not book.apply_snapshot(anchor_bids, anchor_asks):
        raise ValidationFailure("LEDGER_MISMATCH", detail="anchor unappliable")
    seq.L = anchor_L
    seq.state = SYNCING
    seq.snaps += 1
    compare_v(events.header_count, "final snapshot")

    if events.idx != len(events.lines):
        raise ValidationFailure(
            "LEDGER_MISMATCH",
            detail="model stopped %d lines early" % (len(events.lines) - events.idx))
    if trace_pos != len(trace_lines):
        raise ValidationFailure(
            "LEDGER_MISMATCH",
            detail="model produced %d V lines, trace has %d"
                   % (trace_pos, len(trace_lines)))

    # F final-state compare.
    with open(final_path) as f:
        final_lines = [ln.rstrip("\n") for ln in f]
    head = final_lines[0].split("\t")
    if head[0] != "F":
        raise ValidationFailure("LEDGER_MISMATCH", detail="final must start with F")
    want = head[1:9]
    got = [str(seq.state), str(seq.L), str(seq.snaps), str(seq.diffs),
           str(seq.stale), str(seq.resyncs), str(seq.malformed), str(seq.exhausted)]
    if want != got:
        raise ValidationFailure("LEDGER_MISMATCH", detail="F counters mismatch")
    want_levels = [ln.split("\t") for ln in final_lines[1:]]
    got_levels = [["B", str(px), str(q)] for px, q in book.levels(0)] + \
                 [["A", str(px), str(q)] for px, q in book.levels(1)]
    if want_levels != got_levels:
        raise ValidationFailure("LEDGER_MISMATCH", detail="F levels mismatch")

    return seq, book, d_records, chains, snapshot_records, anchor_L, \
        (anchor_bids, anchor_asks)


def events_snapshot_at(events, rec):
    """Re-find the S record by header number (snapshots are rare; linear
    scan from a cached parse)."""
    if not hasattr(events, "_snapshot_cache"):
        events._snapshot_cache = {}
        idx, hdr = 0, 0
        lines = events.lines
        while idx < len(lines):
            head = lines[idx].split("\t")
            hdr += 1
            if head[0] == "S":
                nb, na = int(head[2]), int(head[3])
                bids, asks = [], []
                j = idx + 1
                for _ in range(nb + na):
                    t, px, q = lines[j].split("\t")
                    (bids if t == "B" else asks).append((int(px), int(q)))
                    j += 1
                events._snapshot_cache[hdr] = (int(head[1]), bids, asks)
                idx = j
                continue
            nb, na = int(head[3]), int(head[4])
            idx += 1 + nb + na
    L, bids, asks = events._snapshot_cache[rec]
    return rec, L, bids, asks


def apply_events_to(book, evs):
    for U, u, bids, asks in evs:
        if not book.apply_diff(bids, asks):
            raise ValidationFailure("LEVEL_MISMATCH",
                                    detail="bridge event unappliable")


def diff_levels(a, b):
    """Exact discrepancy list between two books: side, price, qtyA, qtyB."""
    out = []
    for side_name, da, db in (("bid", a.bids, b.bids), ("ask", a.asks, b.asks)):
        for px in sorted(set(da) | set(db)):
            qa, qb = da.get(px), db.get(px)
            if qa != qb:
                kind = "missing_in_B" if qb is None else (
                    "extra_in_B" if qa is None else "qty_mismatch")
                out.append({"side": side_name, "price": px,
                            "qty_A": qa, "qty_B": qb, "kind": kind})
    return out


def validate(log_path, trace_path, final_path, raw_path, pscale=8, qscale=8,
             symbol="BTCUSDT"):
    """Full §7 procedure. Returns the report dict (never raises for
    protocol failures — they become verdict FAIL/INCONCLUSIVE)."""
    report = {"log": log_path, "symbol": symbol, "anomalies": []}
    try:
        events = LogEvents(log_path)
        with open(raw_path) as f:
            raw_lines = [ln.rstrip("\n") for ln in f if ln.strip()]

        seq, book_at_end, d_records, chains, snapshots, L2, Sa_levels = \
            ledger_pass(events, trace_path, final_path)

        # --- step 2: u_head, applied diffs per chain -------------------------
        # Re-run the replay to capture per-event application into chains
        # (the ledger pass above only tracked chain roots).
        ev2 = LogEvents(log_path)
        book2 = Book()
        applied_seq = []          # global ordered applied (U, u, levels, chain_idx)
        seq2 = Sequencer(book2, ev2)
        seq2.start()
        cur_chain = 0
        while ev2.peek_type() == "D":
            _, rec, (U, u), bids, asks = ev2.next_event()
            fetches_before = len(seq2.fetched_ids)
            diffs_before = seq2.diffs
            seq2.on_diff(U, u, bids, asks)
            if len(seq2.fetched_ids) > fetches_before:
                cur_chain += 1
            if seq2.diffs > diffs_before:
                applied_seq.append((U, u, bids, asks, cur_chain))
        # consume the trailing anchor S like the ledger pass
        ev2.fetch()

        u_head = applied_seq[-1][1] if applied_seq else snapshots[0][1]
        report["u_head"] = u_head
        report["L2"] = L2
        report["applied_diffs"] = len(applied_seq)
        report["d_records"] = len(d_records)
        report["raw_lines"] = len(raw_lines)

        # --- step 3 (§10): continuation point + boundary assertion ----------
        nD = len(d_records)
        if len(raw_lines) < nD:
            raise ValidationFailure(
                "ARTIFACT_CORRUPTION",
                detail="raw has %d lines < %d D records" % (len(raw_lines), nD))
        last = d_records[-1] if d_records else None
        if last is not None and not (last[1] == 1 and last[2] == 0):  # not the sentinel
            frame = parse_raw_frame(raw_lines[nD - 1], symbol, pscale, qscale)
            if frame is None or (frame[0], frame[1]) != (last[1], last[2]):
                raise ValidationFailure(
                    "ARTIFACT_CORRUPTION",
                    detail="raw/D boundary mismatch at D record %d" % last[0])

        # --- the bridge (§7 step 3, §8 pseudocode) ---------------------------
        bridge_raw = raw_lines[nD:]

        if L2 == u_head:
            # EC-1: exact boundary — direct compare, empty bridge.
            u_b = L2
            report["u_b"] = u_b
            report["bridge_len"] = 0
            # Derivation A: the replayed book at u_head (anchor excluded).
            ev3 = LogEvents(log_path)
            A = Book()
            s3 = Sequencer(A, ev3)
            s3.start()
            while ev3.peek_type() == "D":
                _, _, (U, u), bids, asks = ev3.next_event()
                s3.on_diff(U, u, bids, asks)
            B = Book()
            if not B.apply_snapshot(Sa_levels[0], Sa_levels[1]):
                raise ValidationFailure("LEVEL_MISMATCH", detail="anchor levels unappliable")
        else:
            parsed_bridge = []
            duplicates = 0
            if L2 > u_head:
                # EC-3: normal — anchor ahead; bridge = post-anchor raw.
                head = u_head
                for ln in bridge_raw:
                    frame = parse_raw_frame(ln, symbol, pscale, qscale)
                    if frame is None:
                        raise ValidationFailure("MALFORMED_BRIDGE_FRAME",
                                                 detail="raw line %r" % ln[:80])
                    U, u, bids, asks = frame
                    if u <= head:
                        duplicates += 1  # EC-13: stale/duplicate skip
                        continue
                    if U > head + 1:
                        raise ValidationFailure("BRIDGE_GAP",
                                                detail="event [%d,%d] after head %d"
                                                      % (U, u, head))
                    parsed_bridge.append(frame)
                    head = u
                    if u >= L2:
                        break
                if not parsed_bridge or parsed_bridge[-1][1] < L2:
                    raise ValidationFailure("BRIDGE_TIMEOUT",
                                            detail="no frame with u >= %d in window" % L2)
                u_b = parsed_bridge[-1][1]
                # Derivation A: replayed book at u_head + bridge events.
                ev3 = LogEvents(log_path)
                b3 = Book()
                s3 = Sequencer(b3, ev3)
                s3.start()
                while ev3.peek_type() == "D":
                    _, _, (U, u), bids, asks = ev3.next_event()
                    s3.on_diff(U, u, bids, asks)
                A = b3
                apply_events_to(A, [(f[0], f[1], f[2], f[3]) for f in parsed_bridge])
            else:
                # EC-5 / EC-12: stale anchor (L2 < u_head).
                report["anomalies"].append("ANCHOR_STALE")
                target = next((e for e in applied_seq if e[1] >= L2), None)
                if target is not None:
                    u_b = target[1]  # first applied boundary >= L2
                    c_idx = target[4]
                    # Bridge = that chain's events with ids in (L2, u_b].
                    chain_evs = [e for e in applied_seq
                                 if e[4] == c_idx and L2 < e[1] <= u_b]
                    raw_part = []
                else:
                    # No applied boundary >= L2 (quiet session, L2 < L1):
                    # the current chain must continue through post-anchor
                    # raw frames to a boundary >= L2 — or the bridge is
                    # impossible.
                    c_idx = cur_chain
                    chain_evs = []
                    u_b = None
                    raw_part = []

                # §4 case guards BEFORE any bridge walking (EC-8 / EC-12).
                root_L = chains[c_idx].root_L
                if root_L > L2 or not any(s[1] <= L2 for s in snapshots[:-1]):
                    raise ValidationFailure(
                        "unrecoverable_gap_in_anchor_bridge",
                        root_chain_L=root_L, L2=L2)

                if target is None:
                    head = u_head
                    for ln in bridge_raw:
                        frame = parse_raw_frame(ln, symbol, pscale, qscale)
                        if frame is None:
                            raise ValidationFailure(
                                "MALFORMED_BRIDGE_FRAME",
                                detail="raw line %r" % ln[:80])
                        U, u, bids, asks = frame
                        if u <= head:
                            duplicates += 1
                            continue
                        if U > head + 1:
                            raise ValidationFailure(
                                "BRIDGE_GAP",
                                detail="event [%d,%d] after head %d" % (U, u, head))
                        raw_part.append(frame)
                        head = u
                        if u >= L2:
                            u_b = u
                            break
                    if u_b is None:
                        raise ValidationFailure(
                            "BRIDGE_TIMEOUT",
                            detail="no applied or raw boundary >= %d" % L2)

                # Derivation A: chain root + that chain's events up to u_b
                # (plus the raw continuation when the boundary lies past
                # u_head).
                A = Book()
                if not A.apply_snapshot(chains[c_idx].root_levels[0],
                                        chains[c_idx].root_levels[1]):
                    raise ValidationFailure("LEVEL_MISMATCH",
                                            detail="chain root unappliable")
                for e in applied_seq:
                    if e[4] == c_idx and e[1] <= u_b:
                        if not A.apply_diff(e[2], e[3]):
                            raise ValidationFailure("LEVEL_MISMATCH",
                                                    detail="chain event unappliable")
                apply_events_to(A, [(f[0], f[1], f[2], f[3]) for f in raw_part])
                parsed_bridge = [(e[0], e[1], e[2], e[3]) for e in chain_evs] + \
                                [(f[0], f[1], f[2], f[3]) for f in raw_part]
                # Derivation B below applies bridge events with u > L2.
            report["u_b"] = u_b
            report["bridge_len"] = len(parsed_bridge)
            report["bridge_duplicates_skipped"] = duplicates

            # Derivation B: S_a + bridge events with u > L2 (EC-13 skips
            # events entirely <= L2; first such event must cover L2+1).
            B = Book()
            if not B.apply_snapshot(Sa_levels[0], Sa_levels[1]):
                raise ValidationFailure("LEVEL_MISMATCH", detail="anchor levels unappliable")
            cover_ok = True
            for (U, u, bids, asks) in parsed_bridge:
                if u <= L2:
                    continue
                if U > L2 + 1:
                    cover_ok = False
                if not B.apply_diff(bids, asks):
                    raise ValidationFailure("LEVEL_MISMATCH",
                                            detail="bridge event unappliable in B")
            if not cover_ok:
                raise ValidationFailure("BRIDGE_GAP", detail="cover event missing for L2+1")

        # --- step 6: exact compare at u_b ------------------------------------
        disc = diff_levels(A, B)
        cb, ca_, _, _ = A.checksum()
        db, da_, _, _ = B.checksum()
        report["checksum_A"] = {"bids": cb, "asks": ca_}
        report["checksum_B"] = {"bids": db, "asks": da_}
        report["levels_A"] = {"bids": len(A.bids), "asks": len(A.asks)}
        report["levels_B"] = {"bids": len(B.bids), "asks": len(B.asks)}
        if disc:
            raise ValidationFailure("LEVEL_MISMATCH", discrepancies=disc)
        report["verdict"] = "PASS"
        return report

    except ValidationFailure as vf:
        report["verdict"] = ("INCONCLUSIVE" if vf.code in ("BRIDGE_TIMEOUT",)
                             else "FAIL")
        report["reason"] = vf.code
        report.update(vf.kw)
        return report


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("log")
    ap.add_argument("trace")
    ap.add_argument("final")
    ap.add_argument("raw")
    ap.add_argument("--price-scale", type=int, default=8)
    ap.add_argument("--qty-scale", type=int, default=8)
    ap.add_argument("--symbol", default="BTCUSDT")
    ap.add_argument("--out", default=None)
    args = ap.parse_args(argv)

    rep = validate(args.log, args.trace, args.final, args.raw,
                   pscale=args.price_scale, qscale=args.qty_scale,
                   symbol=args.symbol)
    text = json.dumps(rep, indent=2)
    if args.out:
        with open(args.out, "w") as f:
            f.write(text + "\n")
    print("anchor_validator: verdict=%s%s"
          % (rep["verdict"],
             " reason=" + rep.get("reason", "") if "reason" in rep else ""))
    print("  u_head=%s L2=%s u_b=%s" % (rep.get("u_head", "?"), rep.get("L2", "?"),
                                        rep.get("u_b", "?")))
    if rep["verdict"] == "PASS":
        return 0
    return 3 if rep["verdict"] == "INCONCLUSIVE" else 1


if __name__ == "__main__":
    sys.exit(main())
