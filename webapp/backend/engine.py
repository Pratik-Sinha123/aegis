"""AEGIS playground backend — engine execution, run store and exports.

The ONLY subprocess the backend ever spawns: the prebuilt aegis_play
binary with a fixed command and JSON on stdin. No shell, no user code,
bounded by timeout and request-size caps enforced upstream in mapping.py.
"""

from __future__ import annotations

import csv
import io
import json
import subprocess
import uuid
from pathlib import Path
from typing import Any


class EngineError(Exception):
    """Engine invocation failed (binary missing, timeout, bad output)."""


def run_engine(binary: Path, command: str, request: dict[str, Any],
               timeout_s: float) -> dict[str, Any]:
    """Run aegis_play <command> with JSON on stdin; return parsed response."""
    payload = json.dumps(request)
    try:
        proc = subprocess.run(
            [str(binary), command],
            input=payload,
            capture_output=True,
            text=True,
            timeout=timeout_s,
        )
    except subprocess.TimeoutExpired:
        raise EngineError(
            f"engine exceeded the {timeout_s:.0f}s timeout; reduce the "
            "dataset size or narrow the run")
    except OSError as e:
        raise EngineError(f"could not launch aegis_play: {e}")
    if not proc.stdout.strip():
        raise EngineError(
            f"engine produced no output (exit {proc.returncode}); "
            f"stderr: {proc.stderr[:500]}")
    try:
        return json.loads(proc.stdout)
    except json.JSONDecodeError:
        raise EngineError(
            f"engine output was not valid JSON; "
            f"stderr: {proc.stderr[:500]}")


# ----------------------------------------------------------------------
# run store
# ----------------------------------------------------------------------

class RunStore:
    """In-memory index + on-disk JSON persistence under data_root/runs."""

    def __init__(self, runs_dir: Path, max_live: int = 200) -> None:
        self.runs_dir = runs_dir
        self.runs_dir.mkdir(parents=True, exist_ok=True)
        self._runs: dict[str, dict[str, Any]] = {}
        self._order: list[str] = []
        self._max_live = max_live

    def create(self, record: dict[str, Any]) -> str:
        run_id = uuid.uuid4().hex[:12]
        record = {"run_id": run_id, **record}
        path = self.runs_dir / f"{run_id}.json"
        path.write_text(json.dumps(record, separators=(",", ":")))
        self._runs[run_id] = record
        self._order.append(run_id)
        while len(self._order) > self._max_live:
            old = self._order.pop(0)
            self._runs.pop(old, None)
        return run_id

    def get(self, run_id: str) -> dict[str, Any] | None:
        # run_id arrives from request URLs: strictly validate it (12 hex
        # chars, exactly the format we generate) BEFORE any path use, so
        # traversal sequences can never reach the filesystem join below.
        rid = run_id or ""
        if len(rid) != 12 or any(c not in "0123456789abcdef" for c in rid):
            return None
        rec = self._runs.get(run_id)
        if rec is not None:
            return rec
        path = self.runs_dir / f"{run_id}.json"
        if not path.is_file() or len(run_id) != 12:
            return None
        rec = json.loads(path.read_text())
        self._runs[run_id] = rec
        self._order.append(run_id)
        return rec

    def list(self) -> list[dict[str, Any]]:
        out = []
        for run_id in reversed(self._order):
            rec = self._runs.get(run_id)
            if rec:
                out.append({
                    "run_id": run_id,
                    "module": rec.get("module"),
                    "dataset_id": rec.get("dataset_id"),
                    "created_at": rec.get("created_at"),
                    "ok": rec.get("ok"),
                })
        return out


# ----------------------------------------------------------------------
# exports
# ----------------------------------------------------------------------

def _csv(rows: list[dict[str, Any]]) -> str:
    if not rows:
        return ""
    buf = io.StringIO()
    cols = list(rows[0].keys())
    w = csv.DictWriter(buf, fieldnames=cols)
    w.writeheader()
    for r in rows:
        w.writerow({k: (json.dumps(v) if isinstance(v, (dict, list))
                        else ("true" if v is True else "false" if v is False else v))
                    for k, v in r.items()})
    return buf.getvalue()


def export_tables(module: str, result: dict[str, Any]) -> dict[str, str]:
    """Module-specific flat tables for CSV export."""
    tables: dict[str, list[dict[str, Any]]] = {}
    if module == "match":
        orders = []
        fills = []
        for o in result.get("order_results", []):
            orders.append({k: v for k, v in o.items() if k != "fills"})
            fills.extend(o.get("fills", []))
        tables["orders"] = orders
        tables["fills"] = fills
        tables["final_levels"] = result.get("final_levels", [])
        tables["order_history"] = [
            {**h, **{f"cancel_{k}": v for k, v in h.get("cancel_reason_lots", {}).items()}}
            for h in result.get("order_history", [])]
    elif module == "trades":
        tables["event_outcomes"] = result.get("event_outcomes", [])
        tables["ledger"] = result.get("ledger", [])
    elif module == "l2":
        tables["event_outcomes"] = result.get("event_outcomes", [])
        tables["final_bids"] = result.get("final_bids", [])
        tables["final_asks"] = result.get("final_asks", [])
    elif module == "sched":
        tables["trace"] = [{"line": ln}
                           for ln in result.get("trace_lines", [])]
    elif module == "latency":
        stats_rows = [
            {"leg": leg, **st}
            for leg, st in result.get("stats", {}).items()]
        tables["stats"] = stats_rows
        hist_rows = []
        for leg, buckets in result.get("histograms", {}).items():
            for b in buckets:
                hist_rows.append({"leg": leg, **b})
        tables["histograms"] = hist_rows
    return {name: _csv(rows) for name, rows in tables.items() if rows}


def export_report(record: dict[str, Any]) -> str:
    """Human-readable markdown explaining exactly what AEGIS did."""
    r = record
    res = r.get("result", {})
    mod = r.get("module", "?")
    lines: list[str] = [
        "# AEGIS Playground Run Report",
        "",
        f"- run id: {r.get('run_id')}",
        f"- module: {res.get('engine', mod)}",
        f"- dataset: {r.get('dataset_filename', 'none (configuration-only)')}",
        f"- rows used: {r.get('rows_used', 0)}",
        f"- executed at: {r.get('created_at', '')} UTC",
        "",
        "## What the engine computed",
        "",
    ]
    if mod == "match":
        fills = sum(len(o.get("fills", []))
                    for o in res.get("order_results", []))
        lines += [
            f"- orders placed: {len(res.get('order_results', []))}",
            f"- fills: {fills}",
            f"- maker fees: {res.get('maker_fee_total')} (integer ticks)",
            f"- taker fees: {res.get('taker_fee_total')} (integer ticks)",
            f"- book invariants: {'PASS' if res.get('book_invariants_ok') else 'FAIL'}",
            "",
            "The order book is the frozen M1 implementation (price-time "
            "priority, four-term conservation per order). Matching follows "
            "the frozen M2 SPEC v1.2: aggressor-side sweeps, self-trade "
            "prevention per the configured policy, and per-order lifecycle "
            "accounting with reason-coded residuals.",
        ]
    elif mod == "trades":
        c = res.get("counters", {})
        lines += [
            f"- final state: {res.get('final_state')}",
            f"- accepted into ledger: {len(res.get('ledger', []))}",
            f"- duplicates: {c.get('duplicates', 0)}",
            f"- gaps opened: {c.get('gaps_opened', 0)} (pages fetched: "
            f"{c.get('gap_pages', 0)})",
            f"- discontinuities (venue holes the REST pool could not fill): "
            f"{c.get('discontinuities', 0)}",
            "",
            "The sequencer applies the frozen T2 contract: anchor, dedup by "
            "id, gap detection with bounded REST backfill, fail-closed "
            "invalidation when recovery is impossible, and monotonic "
            "per-id accounting.",
        ]
    elif mod == "l2":
        c = res.get("counters", {})
        lines += [
            f"- final state: {res.get('final_state')}",
            f"- last update id: {res.get('last_update_id')}",
            f"- snapshots applied: {c.get('snapshots_applied', 0)}",
            f"- diffs applied: {c.get('diffs_applied', 0)}",
            f"- stale dropped: {c.get('stale_dropped', 0)}; "
            f"resyncs: {c.get('resyncs', 0)}; malformed: {c.get('malformed', 0)}",
            f"- book invariant: {'PASS' if res.get('invariant_ok') else 'FAIL'}",
            "",
            "The L2 sequencer applies the frozen M3 rules: cover rule "
            "(U <= last_update_id < u), stale drop, continuity gap -> "
            "snapshot resync, and fail-closed invalidation when no snapshot "
            "is available.",
        ]
    elif mod == "sched":
        c = res.get("counters", {})
        lines += [
            f"- events executed: {c.get('executed', 0)}",
            f"- digest: {res.get('digest_hex')} ({res.get('digest_decimal')})",
            f"- replay self-check identical: "
            f"{res.get('replay_check', {}).get('identical')}",
            f"- final virtual time: {res.get('now_ns')} ns",
            "",
            "The scheduler executes under the frozen total order "
            "(sim_ns, class_rank, seq). The replay self-check re-executed "
            "the same schedule and byte-compared trace and FNV-1a digest: "
            "the run is a pure function of (events, options).",
        ]
    elif mod == "latency":
        lines += [
            f"- samples: {res.get('samples')} | coupling: "
            f"{res.get('coupling')} | seed: {res.get('seed')}",
            f"- draws consumed: {res.get('draws_consumed')}",
        ]
        for leg, st in res.get("stats", {}).items():
            lines.append(
                f"- {leg}: p50 {st.get('p50_ns')} ns | p99 "
                f"{st.get('p99_ns')} ns | max {st.get('max_ns')} ns")
        lines += [
            "",
            "SIMULATED, NOT MEASURED: these draws come from the "
            "configuration-declared discrete distributions of the frozen "
            "T3 latency model. They are reproducible for (config, seed) "
            "and are not wall-clock measurements of any real venue.",
        ]
    conv = r.get("conversion_errors") or []
    if conv:
        lines += ["", "## Conversion notes", ""] + [f"- {e}" for e in conv[:10]]
    lines += ["", "---", "",
              "AEGIS is an audited deterministic engine. This report describes "
              "computation that was actually executed by the C++ binaries; "
              "nothing here is extrapolated."]
    return "\n".join(lines)
