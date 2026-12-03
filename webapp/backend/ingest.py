"""AEGIS playground backend — dataset ingestion and inspection.

Parses uploaded CSV / JSON files with the Python standard library only
(no pandas dependency), profiles every column (type, missing values,
duplicates, numeric ranges, timestamp detection) and produces the
inspection report the UI renders. Ambiguous or unsupported formats are
reported honestly, never guessed silently.
"""

from __future__ import annotations

import csv
import io
import json
import math
import re
from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Any

# Values treated as missing regardless of column type.
MISSING_TOKENS = {"", "null", "NULL", "None", "NaN", "nan", "NA", "N/A",
                  "n/a", "-", "nil", "undefined"}

MAX_JSON_ROWS_HARD_CAP = 1_000_000


class IngestError(Exception):
    """Raised for unsupported or malformed files. Message is user-facing."""


@dataclass
class ColumnProfile:
    name: str
    inferred_type: str  # integer | decimal | boolean | string | timestamp | empty
    missing: int
    distinct: int
    sample_values: list[str] = field(default_factory=list)
    # numeric stats (integer/decimal/timestamp only)
    num_min: float | None = None
    num_max: float | None = None
    # decimal-specific: max digits after the decimal point observed
    max_decimals: int | None = None
    # timestamp-specific
    ts_format: str | None = None
    ts_min: str | None = None
    ts_max: str | None = None
    # raw boolean encoding seen (true/false, 1/0, yes/no)
    bool_style: str | None = None
    notes: list[str] = field(default_factory=list)


@dataclass
class Dataset:
    dataset_id: str
    filename: str
    size_bytes: int
    rows: list[dict[str, str]]
    columns: list[str]
    profiles: dict[str, ColumnProfile]
    findings: list[str]
    parser: str  # csv | json-array | json-lines

    # ------------------------------------------------------------------
    def preview(self, n: int) -> list[dict[str, Any]]:
        out = []
        for row in self.rows[:n]:
            out.append({c: row.get(c, "") for c in self.columns})
        return out

    def numeric_columns(self) -> list[str]:
        return [c for c, p in self.profiles.items()
                if p.inferred_type in ("integer", "decimal")]

    def timestamp_columns(self) -> list[str]:
        return [c for c, p in self.profiles.items()
                if p.inferred_type == "timestamp"]

    def boolean_columns(self) -> list[str]:
        return [c for c, p in self.profiles.items()
                if p.inferred_type == "boolean"]


# ---------------------------------------------------------------------- parse

_TS_ISO_RE = re.compile(
    r"^\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}(:\d{2}(\.\d{1,9})?)?(Z)?$")

_TRUE_TOKENS = {"true", "1", "yes", "y", "t"}
_FALSE_TOKENS = {"false", "0", "no", "n", "f"}


def _looks_int(s: str) -> bool:
    if s == "":
        return False
    try:
        int(s)
        return True
    except ValueError:
        return False


def _looks_decimal(s: str) -> tuple[bool, int]:
    """Return (is_plain_decimal, decimals_after_point). No scientific notation
    and no +/- signs beyond a single leading '-'."""
    m = re.match(r"^-?(\d+)(\.(\d+))?$", s)
    if not m:
        return False, 0
    decimals = len(m.group(3)) if m.group(3) else 0
    return True, decimals


def _classify_column(values: list[str]) -> ColumnProfile:
    """Classify a column from its non-missing string values."""
    non_missing = [v for v in values if v not in MISSING_TOKENS]
    missing = len(values) - len(non_missing)
    distinct = len(set(non_missing))

    if not non_missing:
        p = ColumnProfile(name="", inferred_type="empty", missing=missing,
                          distinct=0)
        p.notes.append("column has no non-missing values")
        return p

    sample = non_missing[:5]

    # timestamp? require ≥80% parseable as ISO 8601 or unix seconds/ms/us
    ts_kind = _timestamp_kind(non_missing[: min(200, len(non_missing))])
    if ts_kind is not None:
        fmt = ts_kind
        try:
            parsed = [_parse_ts(v, fmt) for v in non_missing]
            lo, hi = min(parsed), max(parsed)
            p = ColumnProfile(name="", inferred_type="timestamp", missing=missing,
                              distinct=distinct, sample_values=sample,
                              ts_format=fmt,
                              ts_min=_ts_to_iso(lo), ts_max=_ts_to_iso(hi))
            return p
        except Exception:
            pass

    # boolean?
    lower = {v.lower() for v in non_missing}
    if lower <= _TRUE_TOKENS | _FALSE_TOKENS:
        style = "true/false" if "true" in lower else "1/0"
        return ColumnProfile(name="", inferred_type="boolean", missing=missing,
                              distinct=distinct, sample_values=sample,
                              bool_style=style)

    # integer?
    if all(_looks_int(v) for v in non_missing[:1000]) and _looks_int(non_missing[0]):
        if all(_looks_int(v) for v in non_missing):
            try:
                nums = [int(v) for v in non_missing[:10000]]
                return ColumnProfile(
                    name="", inferred_type="integer", missing=missing,
                    distinct=distinct, sample_values=sample,
                    num_min=float(min(nums)), num_max=float(max(nums)))
            except ValueError:
                pass

    # decimal?
    dec = [_looks_decimal(v) for v in non_missing]
    if all(ok for ok, _ in dec[:1000]) and dec[0][0]:
        if all(ok for ok, _ in dec):
            try:
                nums = [float(v) for v in non_missing[:10000]]
                max_dec = max(d for _, d in dec)
                return ColumnProfile(
                    name="", inferred_type="decimal", missing=missing,
                    distinct=distinct, sample_values=sample,
                    num_min=min(nums), num_max=max(nums), max_decimals=max_dec)
            except ValueError:
                pass

    return ColumnProfile(name="", inferred_type="string", missing=missing,
                         distinct=distinct, sample_values=sample)


def _timestamp_kind(values: list[str]) -> str | None:
    """Detect a consistent timestamp encoding from a sample of values.

    Returns one of: 'iso8601', 'unix_s', 'unix_ms', 'unix_us', 'unix_ns'
    or None if fewer than 80% of the sample fits any known format.
    """
    if not values:
        return None
    votes: dict[str, int] = {}
    for v in values:
        if _TS_ISO_RE.match(v):
            votes["iso8601"] = votes.get("iso8601", 0) + 1
            continue
        if _looks_int(v):
            n = abs(int(v))
            # Magnitude heuristics for unix epochs (2013-2100 range).
            if 1_400_000_000 <= n < 4_200_000_000:
                votes["unix_s"] = votes.get("unix_s", 0) + 1
            elif 1_400_000_000_000 <= n < 4_200_000_000_000:
                votes["unix_ms"] = votes.get("unix_ms", 0) + 1
            elif 1_400_000_000_000_000 <= n < 4_200_000_000_000_000:
                votes["unix_us"] = votes.get("unix_us", 0) + 1
            elif 1_400_000_000_000_000_000 <= n < 4_200_000_000_000_000_000:
                votes["unix_ns"] = votes.get("unix_ns", 0) + 1
            else:
                votes["other_int"] = votes.get("other_int", 0) + 1
        else:
            votes["other"] = votes.get("other", 0) + 1
    best = max(votes, key=votes.get)  # type: ignore[arg-type]
    if best in ("other", "other_int"):
        return None
    if votes[best] / len(values) < 0.8:
        return None
    return best


def _parse_ts(v: str, fmt: str) -> int:
    """Parse a timestamp string to epoch nanoseconds (int)."""
    if fmt == "iso8601":
        s = v.replace("Z", "+00:00").replace(" ", "T")
        dt = datetime.fromisoformat(s)
        if dt.tzinfo is None:
            dt = dt.replace(tzinfo=timezone.utc)
        return int(dt.timestamp() * 1_000_000_000)
    n = int(v)
    return {"unix_s": n * 1_000_000_000,
            "unix_ms": n * 1_000_000,
            "unix_us": n * 1_000,
            "unix_ns": n}[fmt]


def _ts_to_iso(ns: int) -> str:
    dt = datetime.fromtimestamp(ns / 1_000_000_000, tz=timezone.utc)
    return dt.isoformat(timespec="milliseconds").replace("+00:00", "Z")


# ----------------------------------------------------------------- reports

def build_dataset(dataset_id: str, filename: str, raw: bytes) -> Dataset:
    """Parse bytes -> Dataset with column profiles and findings."""
    text, enc_note = _decode(raw)
    rows: list[dict[str, str]] = []
    parser = ""
    findings: list[str] = []
    if enc_note:
        findings.append(enc_note)

    if filename.lower().endswith(".json") or text.lstrip().startswith(("[", "{")):
        rows, parser = _parse_json_rows(text, findings)
    else:
        rows, parser = _parse_csv_rows(text, findings)

    if not rows:
        raise IngestError("no data rows found")

    columns: list[str] = []
    for r in rows[:50]:
        for k in r:
            if k not in columns:
                columns.append(k)

    profiles: dict[str, ColumnProfile] = {}
    for col in columns:
        vals = [r.get(col, "") for r in rows]
        p = _classify_column(vals)
        p.name = col
        profiles[col] = p

    # dataset-level findings
    if any(r.get(col, "") in MISSING_TOKENS for col in columns for r in rows):
        findings.append(
            f"missing values detected in "
            f"{sum(1 for c in columns if profiles[c].missing > 0)} column(s)")
    if parser == "json-lines" and rows and len(rows[0]) != len(columns):
        findings.append("JSON rows have inconsistent keys; union of keys used")

    dup_rows, dup_samples = _duplicate_rows(rows, columns)
    if dup_rows:
        findings.append(
            f"{dup_rows} duplicate row(s) (identical across all columns)")

    return Dataset(
        dataset_id=dataset_id,
        filename=filename,
        size_bytes=len(raw),
        rows=rows,
        columns=columns,
        profiles=profiles,
        findings=findings + [f"parser: {parser}"],
        parser=parser,
    )


def _decode(raw: bytes) -> tuple[str, str | None]:
    for enc in ("utf-8-sig", "utf-8", "latin-1"):
        try:
            return raw.decode(enc), None
        except UnicodeDecodeError:
            continue
    raise IngestError("file is not valid UTF-8 or Latin-1 text")


def _parse_csv_rows(text: str, findings: list[str]) -> tuple[list[dict[str, str]], str]:
    # Leading '#' comment lines are a documented convention for AEGIS
    # uploads (samples use them to label synthetic data); skip them.
    lines = text.splitlines()
    dropped = 0
    while lines and lines[0].lstrip().startswith("#"):
        lines.pop(0)
        dropped += 1
    if dropped:
        findings.append(
            f"{dropped} leading comment line(s) skipped (leading '#')")
        text = "\n".join(lines)
    sample = text[:8192]
    try:
        dialect = csv.Sniffer().sniff(sample, delimiters=",;\t|")
        delim = dialect.delimiter
    except csv.Error:
        delim = ","
        findings.append(
            "could not auto-detect the delimiter; comma assumed")
    reader = csv.DictReader(io.StringIO(text), delimiter=delim)
    if reader.fieldnames is None:
        raise IngestError("CSV has no header row")
    if any((f or "").strip() == "" for f in reader.fieldnames):
        raise IngestError("CSV header contains an empty column name")
    rows: list[dict[str, str]] = []
    for i, r in enumerate(reader):
        if i >= MAX_JSON_ROWS_HARD_CAP:
            findings.append("row cap reached; file truncated")
            break
        clean = {(k or "").strip(): (v if v is not None else "")
                 for k, v in r.items() if k is not None}
        if any(v not in MISSING_TOKENS for v in clean.values()):
            rows.append(clean)
        else:
            findings.append(f"row {i + 2}: entirely empty; skipped")
    if not rows:
        raise IngestError("CSV contains a header but no data rows")
    return rows, "csv"


def _parse_json_rows(text: str, findings: list[str]) -> tuple[list[dict[str, str]], str]:
    stripped = text.strip()
    # JSON array of objects
    if stripped.startswith("["):
        try:
            data = json.loads(stripped)
        except json.JSONDecodeError as e:
            raise IngestError(f"invalid JSON: {e}")
        if not isinstance(data, list):
            raise IngestError("JSON must be an array of objects")
        rows = [_flatten_json_row(x, i, findings) for i, x in enumerate(data)]
        return rows, "json-array"
    # JSON lines
    rows = []
    for i, line in enumerate(stripped.splitlines()):
        if not line.strip():
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError as e:
            raise IngestError(f"JSON line {i + 1} invalid: {e}")
        rows.append(_flatten_json_row(obj, i, findings))
    return rows, "json-lines"


def _flatten_json_row(x: Any, i: int, findings: list[str]) -> dict[str, str]:
    if isinstance(x, dict):
        out: dict[str, str] = {}
        for k, v in x.items():
            if v is None:
                out[k] = ""
            elif isinstance(v, bool):
                out[k] = "true" if v else "false"
            elif isinstance(v, (int, float)):
                out[k] = _num_to_str(v)
            elif isinstance(v, str):
                out[k] = v
            elif isinstance(v, list):
                out[k] = json.dumps(v, separators=(",", ":"))
                if i == 0:
                    findings.append(
                        f"field '{k}' contains nested arrays; serialized as JSON text")
            else:
                out[k] = json.dumps(v, separators=(",", ":"))
        return out
    raise IngestError(f"JSON row {i + 1} is not an object")


def _num_to_str(v: int | float) -> str:
    if isinstance(v, float):
        if math.isnan(v) or math.isinf(v):
            return ""
        if v == int(v) and abs(v) < 1e15:
            return str(int(v))
        return repr(v)
    return str(v)


def _duplicate_rows(rows: list[dict[str, str]],
                    columns: list[str]) -> tuple[int, list[int]]:
    seen: dict[tuple, int] = {}
    dup_count = 0
    dup_idx: list[int] = []
    for i, r in enumerate(rows):
        key = tuple(r.get(c, "") for c in columns)
        if key in seen:
            dup_count += 1
            if len(dup_idx) < 5:
                dup_idx.append(i)
        else:
            seen[key] = i
    return dup_count, dup_idx


def inspection_report(ds: Dataset, settings) -> dict[str, Any]:
    """The JSON the /inspect endpoint returns."""
    cols = []
    for c in ds.columns:
        p = ds.profiles[c]
        entry: dict[str, Any] = {
            "name": c,
            "type": p.inferred_type,
            "missing": p.missing,
            "distinct": p.distinct,
            "sample_values": p.sample_values,
        }
        if p.inferred_type in ("integer", "decimal"):
            entry["min"] = p.num_min
            entry["max"] = p.num_max
        if p.inferred_type == "decimal":
            entry["max_decimals"] = p.max_decimals
        if p.inferred_type == "timestamp":
            entry["format"] = p.ts_format
            entry["min_iso"] = p.ts_min
            entry["max_iso"] = p.ts_max
        if p.inferred_type == "boolean":
            entry["style"] = p.bool_style
        if p.notes:
            entry["notes"] = p.notes
        cols.append(entry)

    dup_rows, _dup_samples = _duplicate_rows(ds.rows, ds.columns)
    return {
        "dataset_id": ds.dataset_id,
        "filename": ds.filename,
        "size_bytes": ds.size_bytes,
        "size_human": _human(ds.size_bytes),
        "row_count": len(ds.rows),
        "column_count": len(ds.columns),
        "parser": ds.parser,
        "columns": cols,
        "preview_rows": ds.preview(settings.preview_rows),
        "duplicate_rows": dup_rows,
        "findings": ds.findings,
    }


def _human(n: int) -> str:
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024.0
    return f"{n} GB"
