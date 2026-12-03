"""AEGIS playground backend — schema mapping, module compatibility and
request construction.

Turns (dataset + user column mapping + module config) into the exact JSON
request aegis_play consumes, with explicit integer scaling (the engines are
integer-only by design) and honest per-row conversion errors. Nothing is
silently coerced: every conversion failure is reported with the offending
row number.
"""

from __future__ import annotations

import json
from typing import Any

from ingest import Dataset, _parse_ts

# Canonical field kinds accepted per mapping target.
KINDS_NUMERIC = ("integer", "decimal")
KINDS_TS = ("timestamp", "integer")

SIDE_BUY_TOKENS = {"buy", "bid", "b", "long"}
SIDE_SELL_TOKENS = {"sell", "ask", "s", "short"}

# ----------------------------------------------------------------------
# Module catalog (single source of truth for the UI)
# ----------------------------------------------------------------------

MODULE_CATALOG: list[dict[str, Any]] = [
    {
        "id": "match",
        "name": "Order Matching Engine (M1 + M2)",
        "engine": "aegis_core",
        "what_it_does":
            "Replays your order stream through the audited price-time-priority "
            "order book with maker/taker fees, self-trade prevention policies "
            "and GTC/IOC/FOK handling. Returns every fill, the resting book, "
            "per-order lifecycle accounting and full invariant checks.",
        "what_it_is_not": "Not a backtester and not a P&L simulator: it "
            "computes execution mechanics, not strategy returns.",
        "required_fields": [
            {"field": "side", "kinds": ["side"], "desc": "buy/sell (or bid/ask)"},
            {"field": "quantity", "kinds": ["numeric"],
             "desc": "order size; decimals scaled to integer lots"},
        ],
        "optional_fields": [
            {"field": "order_id", "kinds": ["integer"],
             "desc": "unique per order; auto row-number if unmapped"},
            {"field": "owner", "kinds": ["integer"],
             "desc": "owner id for self-trade-prevention demos"},
            {"field": "price", "kinds": ["numeric"],
             "desc": "required for limit orders; scaled by price_scale"},
            {"field": "type", "kinds": ["string"],
             "desc": "per-row order type: limit, market, gtc (alias of limit), "
                     "ioc or fok (limit + time-in-force)"},
        ],
        "config": {
            "order_type": {"default": "limit", "options": ["limit", "market"],
                           "desc": "used when no type column is mapped"},
            "tif": {"default": "gtc", "options": ["gtc", "ioc", "fok"]},
            "stp": {"default": "allow",
                    "options": ["allow", "cancel_aggressor",
                                "cancel_resting", "cancel_both"]},
            "maker_bps": {"default": 0, "min": 0, "max": 10000},
            "taker_bps": {"default": 0, "min": 0, "max": 10000},
            "min_price_ticks": {"default": 1, "min": 1},
            "min_quantity_lots": {"default": 1, "min": 1},
            "price_scale": {"default": 100,
                            "desc": "multiplier converting your price units "
                                    "to integer ticks (100 => 2 decimals)"},
            "qty_scale": {"default": 1,
                          "desc": "multiplier converting quantity to integer lots"},
        },
    },
    {
        "id": "trades",
        "name": "AggTrade Sequencer (T2)",
        "engine": "aegis_core",
        "what_it_does":
            "Feeds your aggregated trade stream through the fail-closed "
            "sequencer: anchor, dedup, gap detection and bounded REST backfill "
            "recovery with venue-hole vs discontinuity classification and "
            "per-id accounting.",
        "what_it_is_not": "Not a data-quality linter for arbitrary feeds: it "
            "implements the exact frozen T2 sequencing contract.",
        "required_fields": [
            {"field": "sequence_id", "kinds": ["integer"],
             "desc": "aggregated trade id (strictly increasing ideal, "
                     "non-monotonic rows are classified by the engine)"},
            {"field": "price", "kinds": ["numeric"]},
            {"field": "quantity", "kinds": ["numeric"]},
        ],
        "optional_fields": [
            {"field": "first_id", "kinds": ["integer"],
             "desc": "first underlying trade id; defaults to sequence_id"},
            {"field": "last_id", "kinds": ["integer"],
             "desc": "last underlying trade id; defaults to sequence_id"},
            {"field": "is_buyer_maker", "kinds": ["boolean"],
             "desc": "aggressor side; defaults to false (sell aggressor)"},
            {"field": "timestamp", "kinds": ["timestamp"],
             "desc": "event time; defaults to sequence_id ns (documented)"},
        ],
        "config": {
            "price_scale": {"default": 100},
            "qty_scale": {"default": 1},
            "page_limit": {"default": 500, "min": 1, "max": 5000},
            "max_gap_pages": {"default": 200, "min": 1, "max": 10000},
            "backfill_split": {
                "default": None,
                "desc": "[start_row, end_row) used as the REST backfill pool; "
                        "rows outside the range are the WS stream. Leave unset "
                        "to stream everything with no backfill pool."},
        },
    },
    {
        "id": "l2",
        "name": "L2 Diff Sequencer (M3)",
        "engine": "aegis_core",
        "what_it_does":
            "Replays your top-of-book rows as L2 snapshot/diff events through "
            "the frozen sync state machine: cover rule, stale drops, gap "
            "resyncs, fail-closed invalidation and pxq checksums.",
        "what_it_is_not": "Not a full-depth book: the adapter maps one row to "
            "the row's top-of-book levels; full depth-diff data can use the "
            "explicit events mode.",
        "required_fields": [
            {"field": "bid_price", "kinds": ["numeric"]},
            {"field": "bid_qty", "kinds": ["numeric"]},
            {"field": "ask_price", "kinds": ["numeric"]},
            {"field": "ask_qty", "kinds": ["numeric"]},
        ],
        "optional_fields": [
            {"field": "update_id", "kinds": ["integer"],
             "desc": "venue update id; auto row index if unmapped"},
        ],
        "config": {
            "mode": {"default": "tob_snapshots",
                     "options": ["tob_snapshots", "l2_events"],
                     "desc": "tob_snapshots: each row is an independent "
                             "snapshot; l2_events: rows are diffs with "
                             "U/u continuity (needs update_id)"},
            "min_price_ticks": {"default": 1, "min": 1},
            "price_scale": {"default": 100},
            "qty_scale": {"default": 1},
        },
    },
    {
        "id": "sched",
        "name": "Event Scheduler (T3)",
        "engine": "aegis_sim",
        "what_it_does":
            "Turns each row into a scheduled event on the total-order "
            "deterministic scheduler, executes with causal children, and "
            "returns the byte-reproducible trace + FNV-1a digest with a "
            "replay self-check.",
        "what_it_is_not": "Not a queueing-network simulator: no arrival-rate "
            "stochasticity, no network topology — total order and causality only.",
        "required_fields": [
            {"field": "timestamp", "kinds": ["timestamp", "integer"],
             "desc": "event time; row-index stepping if unmapped"},
        ],
        "optional_fields": [
            {"field": "event_class", "kinds": ["string"],
             "desc": "market_data|decision|order_arrival|ack|fill_notification|internal"},
            {"field": "payload", "kinds": ["numeric"],
             "desc": "integer payload carried on the event"},
        ],
        "config": {
            "run_mode": {"default": "all", "options": ["all", "until"]},
            "until_ns": {"default": None,
                         "desc": "stop time for run_mode=until (epoch ns)"},
            "step_ns": {"default": 1000,
                        "desc": "row spacing when no timestamp column is mapped"},
            "start_ns": {"default": 0},
            "child": {
                "default": None,
                "desc": "{delay, class, id, payload} scheduled after EVERY "
                        "event (causality demo)"},
        },
    },
    {
        "id": "latency",
        "name": "Latency Model (T3)",
        "engine": "aegis_sim",
        "what_it_does":
            "Samples the discrete-distribution latency model (splitmix64 + "
            "Lemire, comonotonic or independent coupling) for feed, decision, "
            "outbound and exchange legs with reproducible draws and percentile "
            "statistics. Configuration-only; no dataset required.",
        "what_it_is_not": "NOT wall-clock measurement and NOT calibrated market "
            "latency: purely synthetic, configuration-declared distributions.",
        "required_fields": [],
        "optional_fields": [],
        "config": {
            "seed": {"default": 20260101},
            "samples": {"default": 20000, "min": 1, "max": 200000},
            "coupling": {"default": "independent",
                         "options": ["independent", "comonotonic"]},
            "provenance": {
                "default": "synthetic-playground-config",
                "desc": "label recorded with every draw set"},
            "legs": {
                "default": {
                    "feed": {"mode": "dist",
                             "points": [[500, 8], [900, 4], [1500, 1]]},
                    "decision": {"mode": "fixed", "ns": 300},
                    "outbound": {"mode": "dist", "points": [[200, 9], [400, 1]]},
                    "exchange": {"mode": "dist",
                                "points": [[1000, 7], [2000, 3]]},
                },
                "desc": "per-leg fixed ns or weighted discrete points "
                        "[delay_ns, weight]"},
        },
    },
]

MODULE_BY_ID = {m["id"]: m for m in MODULE_CATALOG}


class MappingError(Exception):
    """Validation failure; .errors carries user-facing details."""

    def __init__(self, errors: list[str]):
        super().__init__("; ".join(errors[:3]))
        self.errors = errors


# ----------------------------------------------------------------------
# column-kind helpers
# ----------------------------------------------------------------------

def _profile(ds: Dataset, col: str | None):
    if col is None or col not in ds.profiles:
        return None
    return ds.profiles[col]


def _is_side_column(ds: Dataset, col: str) -> bool:
    p = _profile(ds, col)
    if p is None:
        return False
    if p.inferred_type == "boolean":
        return True
    if p.inferred_type != "string":
        return False
    vals = {r.get(col, "").strip().lower() for r in ds.rows[:500]}
    vals.discard("")
    return bool(vals) and vals <= (SIDE_BUY_TOKENS | SIDE_SELL_TOKENS)


def _columns_of_kinds(ds: Dataset, kinds: list[str]) -> list[str]:
    out: list[str] = []
    for c in ds.columns:
        p = ds.profiles[c]
        if p.inferred_type == "empty":
            continue
        if "numeric" in kinds and p.inferred_type in KINDS_NUMERIC:
            out.append(c)
        elif "integer" in kinds and p.inferred_type == "integer":
            out.append(c)
        elif "timestamp" in kinds and p.inferred_type == "timestamp":
            out.append(c)
        elif "boolean" in kinds and p.inferred_type == "boolean":
            out.append(c)
        elif "string" in kinds and p.inferred_type in ("string", "timestamp"):
            out.append(c)
        elif "side" in kinds and _is_side_column(ds, c):
            out.append(c)
    return out


# ----------------------------------------------------------------------
# compatibility detection
# ----------------------------------------------------------------------

def compatibility(ds: Dataset) -> list[dict[str, Any]]:
    """For every module: applicable + human-readable reasons."""
    out: list[dict[str, Any]] = []

    def check(mod_id: str, needed: list[tuple[str, list[str], bool]]) -> None:
        reasons_ok: list[str] = []
        reasons_no: list[str] = []
        for field, kinds, required in needed:
            cols = _columns_of_kinds(ds, kinds)
            if cols:
                reasons_ok.append(f"{field}: usable from {', '.join(cols[:4])}")
            elif required:
                reasons_no.append(
                    f"{field}: no compatible column "
                    f"(needs {'/'.join(kinds)})")
        mod = MODULE_BY_ID[mod_id]
        out.append({
            "module": mod_id,
            "name": mod["name"],
            "engine": mod["engine"],
            "applicable": not reasons_no,
            "reasons": reasons_ok + reasons_no,
            "missing": [r.split(":")[0] for r in reasons_no],
        })

    check("match", [
        ("side", ["side"], True),
        ("quantity", ["numeric"], True),
        ("order_id", ["integer"], False),
        ("price", ["numeric"], False),
        ("owner", ["integer"], False),
    ])
    check("trades", [
        ("sequence_id", ["integer"], True),
        ("price", ["numeric"], True),
        ("quantity", ["numeric"], True),
        ("is_buyer_maker", ["boolean"], False),
        ("timestamp", ["timestamp"], False),
    ])
    check("l2", [
        ("bid_price", ["numeric"], True),
        ("bid_qty", ["numeric"], True),
        ("ask_price", ["numeric"], True),
        ("ask_qty", ["numeric"], True),
        ("update_id", ["integer"], False),
    ])
    check("sched", [
        ("timestamp", ["timestamp", "integer"], True),
        ("event_class", ["string"], False),
        ("payload", ["numeric"], False),
    ])
    out.append({
        "module": "latency",
        "name": MODULE_BY_ID["latency"]["name"],
        "engine": "aegis_sim",
        "applicable": True,
        "reasons": ["configuration-only module: no dataset fields required"],
        "missing": [],
    })
    return out


# ----------------------------------------------------------------------
# value conversion (dataset strings -> engine integers)
# ----------------------------------------------------------------------

def _to_scaled_int(value: str, scale: int, ctx: str) -> int:
    s = value.strip()
    if s == "":
        raise MappingError([f"{ctx}: missing value"])
    try:
        f = float(s)
    except ValueError:
        raise MappingError([f"{ctx}: '{s}' is not numeric"])
    scaled = f * scale
    r = round(scaled)
    if abs(scaled - r) > 1e-6:
        raise MappingError([
            f"{ctx}: '{s}' x {scale} = {scaled} is not an integer; "
            "increase the scale (e.g. price_scale) or clean the value"])
    return int(r)


def _to_int(value: str, ctx: str) -> int:
    s = value.strip()
    if s == "":
        raise MappingError([f"{ctx}: missing value"])
    try:
        return int(s)
    except ValueError:
        try:
            f = float(s)
        except ValueError:
            raise MappingError([f"{ctx}: '{s}' is not an integer"])
        r = round(f)
        if f != r:
            raise MappingError([f"{ctx}: '{s}' is not an integer"])
        return int(r)


def _to_bool(value: str, ctx: str) -> bool:
    s = value.strip().lower()
    if s == "":
        raise MappingError([f"{ctx}: missing value"])
    if s in ("true", "1", "yes", "y", "t"):
        return True
    if s in ("false", "0", "no", "n", "f"):
        return False
    raise MappingError([f"{ctx}: '{value}' is not a boolean"])


def _to_side(value: str, ctx: str) -> str:
    s = value.strip().lower()
    if s in SIDE_BUY_TOKENS:
        return "buy"
    if s in SIDE_SELL_TOKENS:
        return "sell"
    raise MappingError([f"{ctx}: '{value}' is not buy/sell"])


def _to_ts_ns(value: str, fmt: str | None, ctx: str) -> int:
    s = value.strip()
    if s == "":
        raise MappingError([f"{ctx}: missing value"])
    if fmt is None:
        return _to_int(s, ctx)
    return _parse_ts(s, fmt)


# ----------------------------------------------------------------------
# request builders (one per module)
# ----------------------------------------------------------------------

def _validate_mapping_shape(ds: Dataset, module_id: str,
                            mapping: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(mapping, dict):
        raise MappingError(["mapping must be an object of field->column"])
    for field, spec in mapping.items():
        mod = MODULE_BY_ID[module_id]
        known = {f["field"] for f in mod["required_fields"]} | {
            f["field"] for f in mod["optional_fields"]}
        if field not in known:
            raise MappingError([f"unknown mapping field '{field}' for {module_id}"])
        col = spec.get("column") if isinstance(spec, dict) else spec
        if col is not None and col not in ds.columns:
            raise MappingError([f"mapped column '{col}' not in dataset"])
    return mapping


def _require_field(mapping: dict[str, Any], field: str,
                   kinds: list[str], ds: Dataset) -> str | None:
    """Return the mapped column or None; validate kind compatibility."""
    spec = mapping.get(field)
    col = spec.get("column") if isinstance(spec, dict) else spec
    if col is None or col == "":
        return None
    p = _profile(ds, col)
    if p is None:
        raise MappingError([f"field {field}: column '{col}' not found"])
    ok = (
        ("numeric" in kinds and p.inferred_type in KINDS_NUMERIC)
        or ("integer" in kinds and p.inferred_type == "integer")
        or ("timestamp" in kinds and p.inferred_type == "timestamp")
        or ("boolean" in kinds and p.inferred_type == "boolean")
        or ("side" in kinds and _is_side_column(ds, col))
        or ("string" in kinds and p.inferred_type == "string")
    )
    if not ok:
        raise MappingError([
            f"field {field}: column '{col}' has type '{p.inferred_type}', "
            f"not compatible with {'/'.join(kinds)}"])
    return col


def _cfg_int(config: dict[str, Any], key: str, default: int,
             lo: int | None = None, hi: int | None = None) -> int:
    v = config.get(key, default)
    if isinstance(v, bool) or not isinstance(v, int):
        try:
            v = int(v)
        except (TypeError, ValueError):
            raise MappingError([f"config {key} must be an integer"])
    if lo is not None and v < lo:
        raise MappingError([f"config {key} must be >= {lo}"])
    if hi is not None and v > hi:
        raise MappingError([f"config {key} must be <= {hi}"])
    return v


def _cfg_choice(config: dict[str, Any], key: str, default: str,
                options: list[str]) -> str:
    v = config.get(key, default)
    if v not in options:
        raise MappingError([f"config {key} must be one of {options}"])
    return v


def build_match(ds: Dataset, mapping: dict, config: dict,
                limits) -> dict[str, Any]:
    side_col = _require_field(mapping, "side", ["side"], ds)
    qty_col = _require_field(mapping, "quantity", ["numeric"], ds)
    if side_col is None:
        raise MappingError(["field side: required for module match"])
    if qty_col is None:
        raise MappingError(["field quantity: required for module match"])
    id_col = _require_field(mapping, "order_id", ["integer"], ds)
    price_col = _require_field(mapping, "price", ["numeric"], ds)
    owner_col = _require_field(mapping, "owner", ["integer"], ds)
    type_col = _require_field(mapping, "type", ["string"], ds)

    order_type = _cfg_choice(config, "order_type", "limit", ["limit", "market"])
    tif = _cfg_choice(config, "tif", "gtc", ["gtc", "ioc", "fok"])
    stp = _cfg_choice(config, "stp", "allow",
                      ["allow", "cancel_aggressor", "cancel_resting",
                       "cancel_both"])
    maker_bps = _cfg_int(config, "maker_bps", 0, 0, 10000)
    taker_bps = _cfg_int(config, "taker_bps", 0, 0, 10000)
    min_price = _cfg_int(config, "min_price_ticks", 1, 1)
    min_qty = _cfg_int(config, "min_quantity_lots", 1, 1)
    price_scale = _cfg_int(config, "price_scale", 100, 1, 100000)
    qty_scale = _cfg_int(config, "qty_scale", 1, 1, 100000)

    if order_type == "limit" and price_col is None and type_col is None:
        raise MappingError([
            "order_type=limit requires a mapped price column "
            "(or set order_type=market)"])

    orders: list[dict[str, Any]] = []
    errors: list[str] = []
    for i, row in enumerate(ds.rows):
        if i >= limits.max_orders_per_run:
            errors.append(
                f"row cap {limits.max_orders_per_run} reached; dataset truncated")
            break
        ctx = f"row {i + 1}"
        try:
            # Per-row type resolution: limit/market/gtc/ioc/fok.
            otype, otif = order_type, tif
            if type_col:
                tok = row[type_col].strip().lower()
                if tok in ("", "limit", "gtc"):
                    otype, otif = "limit", tif
                elif tok == "market":
                    otype, otif = "market", tif
                elif tok in ("ioc", "fok"):
                    otype, otif = "limit", tok
                else:
                    raise MappingError([
                        f"{ctx}: type '{tok}' not one of "
                        "limit/market/gtc/ioc/fok"])
            if otype == "limit" and price_col is None:
                raise MappingError([
                    f"{ctx}: limit order requires a price; map a price column "
                    "or mark the row market/ioc"])
            order: dict[str, Any] = {
                "op": "place",
                "id": (_to_int(row[id_col], ctx) if id_col else i + 1),
                "owner": (_to_int(row[owner_col], ctx) if owner_col else 0),
                "side": _to_side(row[side_col], ctx),
                "type": otype,
                "lots": _to_scaled_int(row[qty_col], qty_scale, ctx),
                "tif": otif,
            }
            if otype == "limit":
                order["price"] = _to_scaled_int(
                    row[price_col], price_scale, ctx)
            orders.append(order)
        except MappingError as e:
            errors.extend(e.errors)
            if len(errors) > 20:
                errors.append("more conversion errors suppressed")
                break

    if errors and not orders:
        raise MappingError(errors)

    return {
        "command": "match",
        "request": {
            "instrument": {"min_price_ticks": min_price,
                            "min_quantity_lots": min_qty},
            "fees": {"maker_bps": maker_bps, "taker_bps": taker_bps},
            "stp": stp,
            "orders": orders,
        },
        "conversion_errors": errors,
        "rows_used": len(orders),
    }


def build_trades(ds: Dataset, mapping: dict, config: dict,
                 limits) -> dict[str, Any]:
    seq_col = _require_field(mapping, "sequence_id", ["integer"], ds)
    price_col = _require_field(mapping, "price", ["numeric"], ds)
    qty_col = _require_field(mapping, "quantity", ["numeric"], ds)
    if not (seq_col and price_col and qty_col):
        raise MappingError([
            f"trades requires sequence_id, price and quantity "
            f"(got cols: {seq_col}, {price_col}, {qty_col})"])
    first_col = _require_field(mapping, "first_id", ["integer"], ds)
    last_col = _require_field(mapping, "last_id", ["integer"], ds)
    maker_col = _require_field(mapping, "is_buyer_maker", ["boolean"], ds)
    ts_col = _require_field(mapping, "timestamp", ["timestamp"], ds)

    price_scale = _cfg_int(config, "price_scale", 100, 1, 100000)
    qty_scale = _cfg_int(config, "qty_scale", 1, 1, 100000)
    page_limit = _cfg_int(config, "page_limit", 500, 1, 5000)
    max_gap_pages = _cfg_int(config, "max_gap_pages", 200, 1, 10000)
    split = config.get("backfill_split")

    ts_fmt = None
    if ts_col:
        ts_fmt = ds.profiles[ts_col].ts_format

    def row_event(row: dict[str, str], i: int) -> dict[str, Any]:
        ctx = f"row {i + 1}"
        a = _to_int(row[seq_col], ctx)
        p = _to_scaled_int(row[price_col], price_scale, ctx)
        q = _to_scaled_int(row[qty_col], qty_scale, ctx)
        f = _to_int(row[first_col], ctx) if first_col else a
        l = _to_int(row[last_col], ctx) if last_col else a
        if f > l:
            raise MappingError([f"{ctx}: first_id {f} > last_id {l}"])
        t = (_to_ts_ns(row[ts_col], ts_fmt, ctx) if ts_col else a)
        m = (_to_bool(row[maker_col], ctx) if maker_col else False)
        return {"a": a, "p": p, "q": q, "f": f, "l": l, "T": t, "E": t,
                "m": m, "from_ws": True}

    events: list[dict[str, Any]] = []
    backfill: list[dict[str, Any]] = []
    errors: list[str] = []
    lo, hi = None, None
    if split:
        if (not isinstance(split, list) or len(split) != 2
                or not all(isinstance(x, int) and x >= 0 for x in split)):
            raise MappingError(["backfill_split must be [start_row, end_row)"])
        lo, hi = split

    for i, row in enumerate(ds.rows):
        try:
            ev = row_event(row, i)
        except MappingError as e:
            errors.extend(e.errors)
            if len(errors) > 20:
                errors.append("more conversion errors suppressed")
                break
            continue
        if lo is not None and lo <= i < hi:
            ev["from_ws"] = False
            backfill.append(ev)
            if len(backfill) > limits.max_backfill_rows:
                raise MappingError(["backfill pool exceeds the row cap"])
        else:
            events.append(ev)
            if len(events) > limits.max_events_per_run:
                raise MappingError(
                    [f"stream exceeds {limits.max_events_per_run} events"])

    if errors and not events:
        raise MappingError(errors)

    return {
        "command": "trades",
        "request": {
            "page_limit": page_limit,
            "max_gap_pages": max_gap_pages,
            "events": events,
            **({"backfill": backfill} if backfill else {}),
        },
        "conversion_errors": errors,
        "rows_used": len(events) + len(backfill),
    }


def build_l2(ds: Dataset, mapping: dict, config: dict,
             limits) -> dict[str, Any]:
    bidp = _require_field(mapping, "bid_price", ["numeric"], ds)
    bidq = _require_field(mapping, "bid_qty", ["numeric"], ds)
    askp = _require_field(mapping, "ask_price", ["numeric"], ds)
    askq = _require_field(mapping, "ask_qty", ["numeric"], ds)
    uid = _require_field(mapping, "update_id", ["integer"], ds)
    if not (bidp and bidq and askp and askq):
        raise MappingError(["l2 requires bid_price, bid_qty, ask_price, ask_qty"])

    mode = _cfg_choice(config, "mode", "tob_snapshots",
                       ["tob_snapshots", "l2_events"])
    min_price = _cfg_int(config, "min_price_ticks", 1, 1)
    price_scale = _cfg_int(config, "price_scale", 100, 1, 100000)
    qty_scale = _cfg_int(config, "qty_scale", 1, 1, 100000)

    if mode == "l2_events" and uid is None:
        raise MappingError(["l2_events mode requires a mapped update_id column"])

    events: list[dict[str, Any]] = []
    errors: list[str] = []
    for i, row in enumerate(ds.rows):
        if i >= limits.max_events_per_run:
            errors.append(
                f"row cap {limits.max_events_per_run} reached; truncated")
            break
        ctx = f"row {i + 1}"
        try:
            bp = _to_scaled_int(row[bidp], price_scale, ctx)
            bq = _to_scaled_int(row[bidq], qty_scale, ctx)
            ap = _to_scaled_int(row[askp], price_scale, ctx)
            aq = _to_scaled_int(row[askq], qty_scale, ctx)
            bids: list[dict[str, int]] = []
            asks: list[dict[str, int]] = []
            # qty 0 deletes the level: real M3 semantics, so keep zero rows.
            if bq > 0:
                bids = [{"price": bp, "qty": bq}]
            if aq > 0:
                asks = [{"price": ap, "qty": aq}]
            if mode == "l2_events":
                u = _to_int(row[uid], ctx)
                events.append({"kind": "diff", "U": u, "u": u - 1,
                               "bids": bids, "asks": asks})
            else:
                lid = _to_int(row[uid], ctx) if uid else i + 1
                events.append({"kind": "snapshot", "last_update_id": lid,
                               "bids": bids, "asks": asks})
        except MappingError as e:
            errors.extend(e.errors)
            if len(errors) > 20:
                errors.append("more conversion errors suppressed")
                break

    if errors and not events:
        raise MappingError(errors)

    return {
        "command": "l2",
        "request": {"min_price_ticks": min_price, "events": events},
        "conversion_errors": errors,
        "rows_used": len(events),
    }


def build_sched(ds: Dataset, mapping: dict, config: dict,
                 limits) -> dict[str, Any]:
    ts_col = _require_field(mapping, "timestamp", ["timestamp", "integer"], ds)
    cls_col = _require_field(mapping, "event_class", ["string"], ds)
    payload_col = _require_field(mapping, "payload", ["numeric"], ds)

    run_mode = _cfg_choice(config, "run_mode", "all", ["all", "until"])
    step_ns = _cfg_int(config, "step_ns", 1000, 1)
    start_ns = _cfg_int(config, "start_ns", 0, 0)
    until_ns = config.get("until_ns")
    child = config.get("child")

    valid_classes = {"market_data", "decision", "order_arrival", "ack",
                     "fill_notification", "internal"}
    if child is not None:
        if (not isinstance(child, dict) or "delay" not in child
                or not isinstance(child.get("delay"), int)
                or child.get("delay", -1) < 0):
            raise MappingError([
                "child must be {delay: ns >= 0, class?, id?, payload?}"])
        child = dict(child)
        child.setdefault("class", "internal")
        child.setdefault("id", 0)
        child.setdefault("payload", 0)
        if child["class"] not in valid_classes:
            raise MappingError([f"child class must be one of {sorted(valid_classes)}"])

    ts_fmt = None
    if ts_col and ds.profiles[ts_col].inferred_type == "timestamp":
        ts_fmt = ds.profiles[ts_col].ts_format

    events: list[dict[str, Any]] = []
    errors: list[str] = []
    t0 = None
    for i, row in enumerate(ds.rows):
        if i >= limits.max_events_per_run:
            errors.append(
                f"row cap {limits.max_events_per_run} reached; truncated")
            break
        ctx = f"row {i + 1}"
        try:
            if ts_col:
                at = _to_ts_ns(row[ts_col], ts_fmt, ctx)
                if t0 is None:
                    t0 = at
                at -= t0  # relative to first event keeps magnitudes sane
            else:
                at = i * step_ns
            ev: dict[str, Any] = {
                "at": at,
                "class": (_to_class(row[cls_col], ctx) if cls_col
                         else "internal"),
                "id": i + 1,
            }
            if payload_col:
                ev["payload"] = _to_int(row[payload_col], ctx)
            if child:
                ev["children"] = [dict(child)]
            events.append(ev)
        except MappingError as e:
            errors.extend(e.errors)
            if len(errors) > 20:
                errors.append("more conversion errors suppressed")
                break

    if errors and not events:
        raise MappingError(errors)

    req: dict[str, Any] = {
        "start_ns": start_ns,
        "run_mode": run_mode,
        "events": events,
        "replay_check": True,
    }
    if run_mode == "until":
        if until_ns is None or not isinstance(until_ns, int):
            raise MappingError(["run_mode=until requires integer until_ns"])
        req["until_ns"] = until_ns
    return {
        "command": "sched",
        "request": req,
        "conversion_errors": errors,
        "rows_used": len(events),
    }


def _to_class(value: str, ctx: str) -> str:
    v = value.strip().lower().replace(" ", "_")
    valid = {"market_data", "decision", "order_arrival", "ack",
             "fill_notification", "internal"}
    if v not in valid:
        raise MappingError([
            f"{ctx}: event class '{value}' not one of {sorted(valid)}"])
    return v


def build_latency(mapping: dict | None, config: dict,
                  limits) -> dict[str, Any]:
    cfg: dict[str, Any] = {}
    cfg["seed"] = _cfg_int(config, "seed", 20260101, 0)
    cfg["samples"] = _cfg_int(config, "samples", 20000, 1, limits.max_samples)
    cfg["coupling"] = _cfg_choice(config, "coupling", "independent",
                                   ["independent", "comonotonic"])
    cfg["provenance"] = str(config.get(
        "provenance", "synthetic-playground-config"))

    default_legs = MODULE_BY_ID["latency"]["config"]["legs"]["default"]
    legs_in = config.get("legs", default_legs)
    if not isinstance(legs_in, dict) or set(legs_in) != {
            "feed", "decision", "outbound", "exchange"}:
        raise MappingError([
            "legs must be an object with feed/decision/outbound/exchange"])
    legs_in = json.loads(json.dumps(legs_in))  # deep copy of defaults
    legs: dict[str, Any] = {}
    for name, spec in legs_in.items():
        if not isinstance(spec, dict):
            raise MappingError([f"leg {name} must be an object"])
        mode = spec.get("mode")
        if mode == "fixed":
            ns = spec.get("ns")
            if not isinstance(ns, int) or ns < 0:
                raise MappingError([f"leg {name}: fixed mode needs ns >= 0"])
            legs[name] = {"mode": "fixed", "ns": ns}
        elif mode == "dist":
            pts = spec.get("points")
            if (not isinstance(pts, list) or not pts
                    or len(pts) > 4096
                    or not all(isinstance(p, list) and len(p) == 2
                               and isinstance(p[0], int) and p[0] >= 0
                               and isinstance(p[1], int) and p[1] >= 1
                               for p in pts)):
                raise MappingError([
                    f"leg {name}: dist mode needs points=[[delay_ns, weight>=1],...]"])
            legs[name] = {"mode": "dist", "points": pts}
        else:
            raise MappingError([f"leg {name}: mode must be fixed or dist"])
    cfg["legs"] = legs

    return {
        "command": "latency",
        "request": cfg,
        "conversion_errors": [],
        "rows_used": 0,
    }


# ----------------------------------------------------------------------
# dispatcher
# ----------------------------------------------------------------------

BUILDERS = {
    "match": lambda ds, m, c, s: build_match(ds, m, c, s),
    "trades": lambda ds, m, c, s: build_trades(ds, m, c, s),
    "l2": lambda ds, m, c, s: build_l2(ds, m, c, s),
    "sched": lambda ds, m, c, s: build_sched(ds, m, c, s),
}


def build_request(module_id: str, ds: Dataset | None,
                  mapping: dict[str, Any], config: dict[str, Any],
                  limits) -> dict[str, Any]:
    """Validate + build the aegis_play request for a module.

    Returns {command, request, conversion_errors, rows_used}.
    Raises MappingError with .errors on validation failure.
    """
    if module_id not in MODULE_BY_ID:
        raise MappingError([f"unknown module '{module_id}'"])
    if module_id == "latency":
        return build_latency(mapping, config, limits)
    if ds is None:
        raise MappingError([f"module {module_id} requires a dataset"])
    _validate_mapping_shape(ds, module_id, mapping or {})
    return BUILDERS[module_id](ds, mapping or {}, config or {}, limits)
