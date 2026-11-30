#!/usr/bin/env python3
"""AEGIS M3 independent L2 ledger (dual reconciliation, SPEC v1.2).

Re-implements the venue L2 book and the Binance diff-depth sync state
machine from scratch (dict-based, no C++ reuse), replays a recorded feed
log, and compares against the C++ engine:

  * after EVERY processed event: sync state, lastUpdateId, all six
    counters, and both book checksums (V trace lines),
  * at the end: exact level-by-level final state (F file).

A single divergence fails with the exact expected-vs-got line. This is the
same discipline as python/independent_matching_ledger.py: the reference
model must be able to FAIL, and the negative control (one tampered level)
must trip it.

Usage: independent_l2_ledger.py <log> <trace> <final>
"""

import sys

MASK = (1 << 64) - 1
SYNCING, SYNCED, INVALID = 0, 1, 2
STATE_NAME = {SYNCING: "Syncing", SYNCED: "Synced", INVALID: "Invalid"}


def fail(msg):
    print("independent L2 ledger: MISMATCH - " + msg)
    sys.exit(1)


class Book:
    """Venue L2 book: absolute quantity per price level, qty 0 removes."""

    def __init__(self, min_price=1):
        self.min_price = min_price
        self.bids = {}
        self.asks = {}

    def _validate(self, levels, snapshot_mode):
        for px, q in levels:
            if px < self.min_price:
                return False
            if q < 0:
                return False
            if snapshot_mode and q == 0:
                return False
        return True

    def apply_snapshot(self, bids, asks):
        if not self._validate(bids, True) or not self._validate(asks, True):
            return False
        self.bids = {px: q for px, q in bids}  # last duplicate wins
        self.asks = {px: q for px, q in asks}
        return True

    def apply_diff(self, bids, asks):
        if not self._validate(bids, False) or not self._validate(asks, False):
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


class Sequencer:
    """Mirror of aegis::DiffSequencer — kept line-for-line equivalent."""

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

    def _resync(self):
        self.resyncs += 1
        last_u, bids, asks = self.source.fetch()
        if not self.book.apply_snapshot(bids, asks):
            self.state = INVALID
            return False
        self.L = last_u
        self.state = SYNCING
        self.snaps += 1
        return True

    def start(self):
        last_u, bids, asks = self.source.fetch()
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


class LogReplay:
    """Reads the arrival-order log; S records are consumed only by fetches."""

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
            fail("log truncated")
        head = self.lines[self.idx].split("\t")
        self.header_count += 1
        header_line = self.header_count
        tag = head[0]
        if tag == "S":
            L, nb, na = int(head[1]), int(head[2]), int(head[3])
        elif tag == "D":
            L = None
            nb, na = int(head[3]), int(head[4])
        else:
            fail("unexpected log line: %r" % self.lines[self.idx])
        self.idx += 1
        bids, asks = [], []
        for _ in range(nb + na):
            if self.idx >= len(self.lines):
                fail("log truncated in level lines")
            t, px, q = self.lines[self.idx].split("\t")
            px, q = int(px), int(q)
            (bids if t == "B" else asks).append((px, q))
            self.idx += 1
        if tag == "S":
            return ("S", header_line, L, bids, asks)
        return ("D", header_line, (int(head[1]), int(head[2])), bids, asks)

    def fetch(self):
        if self.peek_type() != "S":
            fail("model fetch expected S but next is %r (C++ fetched at a "
                 "different point)" % self.peek_type())
        _, _, L, bids, asks = self.next_event()
        return L, bids, asks


def v_fields(seq, header_line):
    b, a, nb, na = seq.book.checksum()
    return [
        str(header_line), str(seq.state), str(seq.L), str(seq.snaps),
        str(seq.diffs), str(seq.stale), str(seq.resyncs), str(seq.malformed),
        str(seq.exhausted), str(b), str(a), str(nb), str(na),
    ]


def main(log_path, trace_path, final_path):
    reader = LogReplay(log_path)
    book = Book()
    seq = Sequencer(book, reader)

    with open(trace_path) as f:
        trace_lines = [ln.rstrip("\n") for ln in f]
    trace_pos = 0

    def compare_v(header_line, where):
        nonlocal trace_pos
        if trace_pos >= len(trace_lines):
            fail("C++ trace has more events than the model replayed (%s)" % where)
        want = trace_lines[trace_pos].split("\t")
        got = v_fields(seq, header_line)
        if want != ["V"] + got:
            fail("V line %d (%s)\n  expected: %s\n  got:      %s"
                 % (trace_pos + 1, where, "\t".join(want), "\t".join(["V"] + got)))
        trace_pos += 1

    if reader.peek_type() != "S":
        fail("log must begin with a snapshot")
    seq.start()  # consumes the first S
    compare_v(1, "initial snapshot")

    events = 0
    while reader.peek_type() == "D":
        _, header_line, (U, u), bids, asks = reader.next_event()
        seq.on_diff(U, u, bids, asks)
        compare_v(header_line, "event at log header #%d" % header_line)
        events += 1

    # The producer's final forced resync: last S record.
    seq._resync()
    compare_v(reader.header_count, "final snapshot")
    if reader.idx != len(reader.lines):
        fail("model stopped %d lines early (fetch/event desync)"
             % (len(reader.lines) - reader.idx))

    if trace_pos != len(trace_lines):
        fail("model produced %d V lines but trace has %d" % (trace_pos, len(trace_lines)))

    # Exact final-state compare.
    with open(final_path) as f:
        final_lines = [ln.rstrip("\n") for ln in f]
    head = final_lines[0].split("\t")
    if head[0] != "F":
        fail("final file must start with F")
    want = [head[1], head[2], head[3], head[4], head[5], head[6], head[7], head[8]]
    got = [str(seq.state), str(seq.L), str(seq.snaps), str(seq.diffs),
           str(seq.stale), str(seq.resyncs), str(seq.malformed), str(seq.exhausted)]
    if want != got:
        fail("final counters/state\n  expected: %s\n  got:      %s" % (want, got))

    want_levels = [ln.split("\t") for ln in final_lines[1:]]
    got_levels = [["B", str(px), str(q)] for px, q in book.levels(0)] + \
                 [["A", str(px), str(q)] for px, q in book.levels(1)]
    if want_levels != got_levels:
        fail("final levels differ (%d C++ vs %d model rows)" % (len(want_levels), len(got_levels)))

    print("independent L2 ledger: %d events replayed, %d fetches, "
          "state=%s L=%d snaps=%d diffs=%d stale=%d resyncs=%d malformed=%d"
          % (events, seq.resyncs + 1, STATE_NAME[seq.state], seq.L, seq.snaps,
             seq.diffs, seq.stale, seq.resyncs, seq.malformed))
    print("independent L2 ledger: RECONCILED - C++ engine and Python reference "
          "agree on every event, counter, checksum and final level")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        print("usage: independent_l2_ledger.py <log> <trace> <final>")
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3]))
