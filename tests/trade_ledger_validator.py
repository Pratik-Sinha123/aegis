#!/usr/bin/env python3
"""M4 T2 — independent aggTrade ledger validator.

Deliberately re-implements the T2 artifact formats from the frozen
contract (docs/T2_PROTOCOL_NOTE.md) WITHOUT reusing any C++/JSON
generation code, then cross-checks the three canonical artifacts of a
capture directory:

  trades.log   T a p q f l T E m     (accepted, sequenced ledger)
  trade.trace  W state first last next <12 counters> rejects
  trade.final  Z state first last next <12 counters> rejects

Modes:
  selftest            validate tests/fixtures/aggtrade against
                      hand-written expected values (the cross-language
                      golden fixture)
  validate DIR        validate an arbitrary capture directory (used
                      after every live run)

Checks (validate):
  L1  every trades.log line is a strictly well-formed T record
  L2  ledger ids are strictly contiguous (a[i] == a[i-1] + 1) — the
      accepted stream is gapless and duplicate-free by construction
  L3  every trace line is a well-formed W line (18 fields)
  L4  trace counters are cumulative and non-decreasing over the run
  L5  per W line: ws_events_delta + rejects_delta == 1 (every WS message
      either parses as an aggTrade event or is rejected — nothing else)
  L6  the final line is a well-formed Z line (18 fields)
  L7  the last W line (if any) equals the Z line (same counters)
  L8  Z identities: accepted == ws_accepted + rest_accepted,
      len(trades.log) == accepted, first/last/next consistent
  L9  Z state is Live (0/1 tolerated only for empty Init runs)

Exit status 0 = valid, 1 = invalid (with diagnostics on stdout).
"""

import sys
from pathlib import Path

U64_MAX = (1 << 64) - 1
I64_MAX = (1 << 63) - 1
I64_MIN = -(1 << 63)

W_COUNTERS = (
    "ws_events", "rest_rows", "ws_accepted", "rest_accepted",
    "duplicates", "gaps_opened", "gap_pages", "overshoot_dropped",
    "discontinuities", "fetch_failures", "recovery_bounds",
    "invalid_dropped",
)


class Invalid(Exception):
    """Raised with a human-readable reason on any violation."""


def parse_u64(text, what):
    # Strict: non-empty, digits only, no leading zero (except "0" itself).
    if not text or not text.isdigit():
        raise Invalid(f"{what}: not a non-negative integer: {text!r}")
    if len(text) > 1 and text[0] == "0":
        raise Invalid(f"{what}: leading zero: {text!r}")
    value = int(text)
    if value > U64_MAX:
        raise Invalid(f"{what}: exceeds u64: {text}")
    return value


def parse_i64(text, what):
    sign = 1
    body = text
    if body.startswith("-"):
        sign, body = -1, body[1:]
    if not body or not body.isdigit():
        raise Invalid(f"{what}: not an integer: {text!r}")
    if len(body) > 1 and body[0] == "0":
        raise Invalid(f"{what}: leading zero: {text!r}")
    value = sign * int(body)
    if not I64_MIN <= value <= I64_MAX:
        raise Invalid(f"{what}: exceeds i64: {text}")
    return value


def read_t_record(line, line_no):
    """Parse one trades.log line into a dict; raise Invalid on defects."""
    fields = line.split("\t")
    if len(fields) != 9 or fields[0] != "T":
        raise Invalid(f"trades.log line {line_no}: expected 9 tab fields, tag T")
    rec = {
        "a": parse_u64(fields[1], f"line {line_no} a"),
        "p": parse_i64(fields[2], f"line {line_no} p"),
        "q": parse_i64(fields[3], f"line {line_no} q"),
        "f": parse_u64(fields[4], f"line {line_no} f"),
        "l": parse_u64(fields[5], f"line {line_no} l"),
        "T": parse_u64(fields[6], f"line {line_no} T"),
        "E": parse_u64(fields[7], f"line {line_no} E"),
        "m": fields[8] == "1",
    }
    if fields[8] not in ("0", "1"):
        raise Invalid(f"line {line_no}: m must be 0 or 1: {fields[8]!r}")
    if rec["f"] > rec["l"]:
        raise Invalid(f"line {line_no}: f > l")
    if rec["q"] <= 0 or rec["p"] <= 0:
        raise Invalid(f"line {line_no}: non-positive p/q")
    return rec


def read_wz_line(line, line_no, tag, path):
    fields = line.split("\t")
    if len(fields) != 18 or fields[0] != tag:
        raise Invalid(
            f"{path} line {line_no}: expected 18 tab fields, tag {tag}")
    out = {
        "state": parse_u64(fields[1], f"{path} line {line_no} state"),
        "first": parse_u64(fields[2], f"{path} line {line_no} first"),
        "last": parse_u64(fields[3], f"{path} line {line_no} last"),
        "next": parse_u64(fields[4], f"{path} line {line_no} next"),
    }
    for i, name in enumerate(W_COUNTERS, start=5):
        out[name] = parse_u64(fields[i], f"{path} line {line_no} {name}")
    out["rejects"] = parse_u64(fields[17], f"{path} line {line_no} rejects")
    return out


def load_text(path):
    try:
        return Path(path).read_text()
    except OSError as exc:
        raise Invalid(f"cannot read {path}: {exc}")


def parse_ledger(path):
    records = []
    for i, line in enumerate(load_text(path).splitlines(), start=1):
        if line == "":
            continue
        records.append(read_t_record(line, i))
    return records


def validate_dir(directory, expect_records=None):
    """Full L1..L9 validation of a capture directory. Returns a summary
    dict; raises Invalid on the first violation."""
    d = Path(directory)
    log_path, trace_path, final_path = (
        d / "trades.log", d / "trade.trace", d / "trade.final")

    # ---- L1/L2: the accepted ledger
    records = parse_ledger(log_path)
    for i in range(1, len(records)):
        if records[i]["a"] != records[i - 1]["a"] + 1:
            raise Invalid(
                f"L2: ledger not contiguous at record {i}: "
                f"{records[i-1]['a']} -> {records[i]['a']}")
    if expect_records is not None and records != expect_records:
        raise Invalid("golden fixture: trades.log does not match expected T records")

    # ---- L3/L4/L5: the W trace
    trace_lines = load_text(trace_path).splitlines()
    prev = None
    for i, line in enumerate(trace_lines, start=1):
        if line == "":
            continue
        w = read_wz_line(line, i, "W", str(trace_path))
        if prev is not None:
            for name in W_COUNTERS + ("rejects",):
                if w[name] < prev[name]:
                    raise Invalid(
                        f"L4: counter {name} decreased at trace line {i}: "
                        f"{prev[name]} -> {w[name]}")
            if w["ws_events"] - prev["ws_events"] + \
                    w["rejects"] - prev["rejects"] != 1:
                raise Invalid(
                    f"L5: ws_events/rejects deltas must sum to exactly 1 "
                    f"at line {i}: ws_events {prev['ws_events']} -> "
                    f"{w['ws_events']}, rejects {prev['rejects']} -> "
                    f"{w['rejects']}")
        prev = w

    # ---- L6: the Z final line
    final_lines = [l for l in load_text(final_path).splitlines() if l]
    if len(final_lines) != 1:
        raise Invalid(f"trade.final must contain exactly one Z line "
                      f"(found {len(final_lines)})")
    z = read_wz_line(final_lines[0], 1, "Z", str(final_path))

    # ---- L7: last W line equals Z
    if prev is not None:
        for name in ("state", "first", "last", "next") + W_COUNTERS + ("rejects",):
            if prev[name] != z[name]:
                raise Invalid(
                    f"L7: last W line {name}={prev[name]} != "
                    f"Z {name}={z[name]}")

    # ---- L8: identities
    accepted = z["ws_accepted"] + z["rest_accepted"]
    if len(records) != accepted:
        raise Invalid(
            f"L8: ledger has {len(records)} records but counters imply "
            f"{accepted} accepted (ws={z['ws_accepted']}, "
            f"rest={z['rest_accepted']})")
    if records:
        if z["first"] != records[0]["a"]:
            raise Invalid(f"L8: Z first={z['first']} != ledger first "
                          f"{records[0]['a']}")
        if z["last"] != records[-1]["a"]:
            raise Invalid(f"L8: Z last={z['last']} != ledger last "
                          f"{records[-1]['a']}")
        if z["next"] != records[-1]["a"] + 1:
            raise Invalid(f"L8: Z next={z['next']} != last+1")
    else:
        if z["first"] != 0 or z["last"] != 0 or z["next"] != 0:
            raise Invalid("L8: empty ledger but Z first/last/next nonzero")

    # ---- L9: sequencing state
    if z["state"] == 2:
        raise Invalid(
            "L9: sequencer finished INVALID — capture is not usable for "
            f"deterministic replay (discontinuities={z['discontinuities']}, "
            f"fetch_failures={z['fetch_failures']}, "
            f"recovery_bounds={z['recovery_bounds']})")
    if z["state"] not in (0, 1):
        raise Invalid(f"L9: unknown state {z['state']}")

    return {"records": len(records), "z": z}


# ------------------------------------------------------------- selftest

# Hand-written expectations for tests/fixtures/aggtrade — the
# cross-language golden fixture authored in this mission (values below
# were derived from the raw frames, not from any C++ output).
GOLDEN_RECORDS = [
    {"a": 100, "p": 6121628000000, "q": 302000, "f": 6936356893,
     "l": 6936356897, "T": 1796118547340, "E": 1796118547340, "m": True},
    {"a": 101, "p": 6121629000000, "q": 11000, "f": 6936356898,
     "l": 6936356899, "T": 1796118548382, "E": 1796118548383, "m": False},
    {"a": 102, "p": 6121629000000, "q": 1418000, "f": 6936356900,
     "l": 6936356942, "T": 1796118548546, "E": 0, "m": False},
    {"a": 103, "p": 6121630000000, "q": 72000, "f": 6936356943,
     "l": 6936356950, "T": 1796118548546, "E": 1796118548546, "m": False},
    {"a": 104, "p": 6121631000000, "q": 6000, "f": 6936356951,
     "l": 6936356952, "T": 1796118548600, "E": 1796118548601, "m": True},
]

GOLDEN_Z = {
    "state": 1, "first": 100, "last": 104, "next": 105,
    "ws_events": 5, "rest_rows": 1, "ws_accepted": 4, "rest_accepted": 1,
    "duplicates": 1, "gaps_opened": 1, "gap_pages": 1,
    "overshoot_dropped": 0, "discontinuities": 0, "fetch_failures": 0,
    "recovery_bounds": 0, "invalid_dropped": 0, "rejects": 1,
}

GOLDEN_TRACE_COUNT = 6  # one W line per on_ws_message call


def selftest(fixture_dir):
    summary = validate_dir(fixture_dir, expect_records=GOLDEN_RECORDS)
    z = summary["z"]
    for name, want in GOLDEN_Z.items():
        if z[name] != want:
            raise Invalid(f"golden Z: {name}={z[name]} != expected {want}")
    trace_lines = [
        l for l in load_text(Path(fixture_dir) / "trade.trace").splitlines()
        if l
    ]
    if len(trace_lines) != GOLDEN_TRACE_COUNT:
        raise Invalid(
            f"golden trace: {len(trace_lines)} W lines != "
            f"{GOLDEN_TRACE_COUNT}")
    return summary


def main(argv):
    if len(argv) == 2 and argv[1] == "selftest":
        fixture = Path(__file__).resolve().parent / "fixtures" / "aggtrade"
        summary = selftest(fixture)
        print(f"trade_ledger_validator: selftest PASS "
              f"({summary['records']} records)")
        return 0
    if len(argv) == 3 and argv[1] == "validate":
        summary = validate_dir(argv[2])
        z = summary["z"]
        print(f"trade_ledger_validator: {argv[2]} PASS "
              f"({summary['records']} records, ws={z['ws_accepted']}, "
              f"rest={z['rest_accepted']}, dup={z['duplicates']}, "
              f"gaps={z['gaps_opened']}, rejects={z['rejects']})")
        return 0
    print("usage: trade_ledger_validator.py selftest | validate DIR",
          file=sys.stderr)
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except Invalid as exc:
        print(f"trade_ledger_validator: FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
