"""AEGIS Playground — FastAPI application.

Upload -> Inspect -> Map -> Validate -> Configure -> Execute -> Explore ->
Export. The backend executes the REAL C++ engines via the aegis_play
binary (thin JSON binding, no engine modifications). Static frontend is
served from ../frontend when present.

Run:  uvicorn app:app --host 0.0.0.0 --port 8000
"""

from __future__ import annotations

import asyncio
import secrets
import threading
import uuid
from contextlib import asynccontextmanager
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

from fastapi import FastAPI, File, HTTPException, UploadFile
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import JSONResponse, PlainTextResponse, Response
from fastapi.staticfiles import StaticFiles

from config import settings
from engine import EngineError, RunStore, export_report, export_tables, run_engine
from ingest import IngestError, build_dataset, inspection_report
from mapping import (MODULE_CATALOG, MODULE_BY_ID, MappingError,
                     build_request, compatibility)
from samples import SAMPLES, generate_synthetic


# ------------------------------------------------------------------ state

class AppState:
    def __init__(self) -> None:
        self.datasets: dict[str, dict[str, Any]] = {}
        self.runs = RunStore(settings.data_root / "runs",
                             settings.max_live_runs)
        self.binary: Path | None = None
        self.binary_note: str = "not resolved"
        self.run_slots = threading.BoundedSemaphore(
            settings.max_concurrent_runs)


STATE = AppState()


@asynccontextmanager
async def lifespan(_: FastAPI):
    settings.ensure_dirs()
    binary = settings.find_binary()
    if binary is None:
        binary = settings.scratch_build()
        STATE.binary_note = (
            "auto-built from the frozen CMake target at startup"
            if binary else "NOT FOUND: set AEGIS_PLAY_BIN or build aegis_play")
    else:
        STATE.binary_note = f"found at {binary}"
    STATE.binary = binary
    yield


app = FastAPI(
    title="AEGIS Playground API",
    description=(
        "Quantitative Execution & Market Simulation Playground over the "
        "audited AEGIS C++20 engines. All computation is executed by the "
        "real binaries; nothing is simulated at the API layer."),
    version="1.0.0",
    lifespan=lifespan,
)

app.add_middleware(
    CORSMiddleware, allow_origins=["*"], allow_methods=["*"],
    allow_headers=["*"],
)


# ------------------------------------------------- auth gate (public mode)
# When AEGIS_ACCESS_TOKEN is set, all /api routes except /api/health
# require the token (X-Access-Token header, or ?token= for browser
# downloads). Constant-time comparison; no sessions, no cookies.
_PUBLIC_PATHS = {"/api/health"}


@app.middleware("http")
async def auth_gate(request, call_next):
    if (settings.access_token and request.url.path.startswith("/api")
            and request.url.path not in _PUBLIC_PATHS):
        supplied = (request.headers.get("x-access-token")
                    or request.query_params.get("token", ""))
        if not secrets.compare_digest(supplied, settings.access_token):
            return _err(401, "unauthorized: send X-Access-Token header "
                             "(or ?token=... for downloads)")
    return await call_next(request)


# ------------------------------------------------------------ error model

def _err(status: int, message: str, **extra: Any) -> JSONResponse:
    return JSONResponse({"error": message, **extra}, status_code=status)


@app.exception_handler(IngestError)
async def _ingest_err(_: Any, e: IngestError):
    return _err(400, str(e))


@app.exception_handler(MappingError)
async def _mapping_err(_: Any, e: MappingError):
    return _err(422, str(e), errors=e.errors)


@app.exception_handler(EngineError)
async def _engine_err(_: Any, e: EngineError):
    return _err(502, str(e))


# ------------------------------------------------------------ meta

@app.get("/api/health")
def health() -> dict[str, Any]:
    return {
        "ok": True,
        "service": "aegis-playground",
        "engine_binary": ("available" if settings.access_token
                          else STATE.binary_note),
        "engine_ready": STATE.binary is not None,
        "limits": {
            "max_upload_bytes": settings.max_upload_bytes,
            "max_rows": settings.max_rows,
            "max_orders_per_run": settings.max_orders_per_run,
            "max_events_per_run": settings.max_events_per_run,
            "subprocess_timeout_s": settings.subprocess_timeout_s,
        },
    }


@app.get("/api/modules")
def modules() -> dict[str, Any]:
    return {
        "modules": MODULE_CATALOG,
        "note": "Every module executes the frozen, audited C++ engine; "
                "the API layer only converts data and formats results.",
    }


# ------------------------------------------------------------ datasets

def _get_dataset(dataset_id: str) -> dict[str, Any]:
    ds = STATE.datasets.get(dataset_id)
    if ds is None:
        raise HTTPException(404, "dataset not found (uploads are ephemeral)")
    return ds


def _store_dataset(filename: str, raw: bytes) -> dict[str, Any]:
    if len(raw) > settings.max_upload_bytes:
        raise HTTPException(
            413, f"file exceeds the {settings.max_upload_bytes} byte limit")
    dataset_id = uuid.uuid4().hex[:12]
    ds = build_dataset(dataset_id, filename, raw)
    if len(ds.rows) > settings.max_rows:
        raise HTTPException(
            413, f"dataset exceeds the {settings.max_rows} row limit")
    record = {
        "dataset": ds,
        "raw": raw,
        "uploaded_at": datetime.now(timezone.utc).isoformat(),
    }
    STATE.datasets[dataset_id] = record
    (settings.data_root / "datasets" / f"{dataset_id}.bin").write_bytes(raw)
    return record


@app.post("/api/upload")
async def upload(file: UploadFile = File(...)) -> dict[str, Any]:
    raw = await file.read()
    if not raw:
        raise HTTPException(400, "uploaded file is empty")
    name = (file.filename or "").lower()
    if not name.endswith((".csv", ".tsv", ".json", ".jsonl", ".txt")):
        raise HTTPException(
            400, "unsupported file type: upload .csv, .tsv, .json, "
                 ".jsonl or .txt")
    record = _store_dataset(file.filename or "upload.csv", raw)
    report = inspection_report(record["dataset"], settings)
    report["compatibility"] = compatibility(record["dataset"])
    return report


@app.get("/api/datasets")
def datasets() -> dict[str, Any]:
    out = []
    for did, rec in list(STATE.datasets.items())[-50:]:
        ds = rec["dataset"]
        out.append({
            "dataset_id": did,
            "filename": ds.filename,
            "row_count": len(ds.rows),
            "column_count": len(ds.columns),
            "uploaded_at": rec["uploaded_at"],
        })
    return {"datasets": out}


@app.get("/api/datasets/{dataset_id}")
def dataset_inspect(dataset_id: str) -> dict[str, Any]:
    rec = _get_dataset(dataset_id)
    report = inspection_report(rec["dataset"], settings)
    report["compatibility"] = compatibility(rec["dataset"])
    return report


@app.get("/api/datasets/{dataset_id}/compatibility")
def dataset_compat(dataset_id: str) -> dict[str, Any]:
    rec = _get_dataset(dataset_id)
    return {"compatibility": compatibility(rec["dataset"])}


@app.post("/api/datasets/{dataset_id}/validate")
async def validate(dataset_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """Dry run: build the exact engine request without executing it."""
    rec = _get_dataset(dataset_id)
    module = body.get("module")
    if module not in MODULE_BY_ID:
        raise HTTPException(400, f"unknown module '{module}'")
    built = build_request(
        module, rec["dataset"], body.get("mapping") or {},
        body.get("config") or {}, settings)
    return {
        "valid": True,
        "command": built["command"],
        "engine_request": built["request"],
        "conversion_errors": built["conversion_errors"],
        "rows_used": built["rows_used"],
        "binary": STATE.binary_note,
    }


# ------------------------------------------------------------ runs

class RunBusy(Exception):
    """All engine subprocess slots are occupied."""


@app.exception_handler(RunBusy)
async def _busy_err(_: Any, e: RunBusy):
    return _err(429, "engine busy: too many concurrent runs, "
                     "retry shortly")


async def _execute(dataset_id: str | None, module: str, mapping: dict,
                   config: dict) -> dict[str, Any]:
    if STATE.binary is None:
        raise EngineError(
            "engine binary unavailable: " + STATE.binary_note)
    rec = _get_dataset(dataset_id) if dataset_id else None
    built = build_request(module, rec["dataset"] if rec else None,
                          mapping, config, settings)
    started = datetime.now(timezone.utc)
    if not STATE.run_slots.acquire(blocking=False):
        raise RunBusy()
    try:
        # Execute the engine subprocess in a worker thread so one long
        # run can never block the event loop (and therefore the API).
        response = await asyncio.to_thread(
            run_engine, STATE.binary, built["command"], built["request"],
            settings.subprocess_timeout_s)
    finally:
        STATE.run_slots.release()
    finished = datetime.now(timezone.utc)
    if not response.get("ok"):
        raise EngineError(
            "engine rejected the run: " + str(response.get("error")))
    record = {
        "module": module,
        "dataset_id": dataset_id,
        "dataset_filename": rec["dataset"].filename if rec else None,
        "mapping": mapping,
        "config": config,
        "command": built["command"],
        "engine_request": built["request"],
        "conversion_errors": built["conversion_errors"],
        "rows_used": built["rows_used"],
        "ok": True,
        "duration_ms": int((finished - started).total_seconds() * 1000),
        "created_at": started.isoformat(),
        "result": response["result"],
    }
    run_id = STATE.runs.create(record)
    return {"run_id": run_id, **record}


@app.post("/api/runs")
async def create_run(body: dict[str, Any]) -> dict[str, Any]:
    module = body.get("module")
    if module not in MODULE_BY_ID:
        raise HTTPException(400, f"unknown module '{module}'")
    dataset_id = body.get("dataset_id")
    if module != "latency" and not dataset_id:
        raise HTTPException(400, f"module {module} requires a dataset_id")
    return await _execute(dataset_id, module, body.get("mapping") or {},
                          body.get("config") or {})


@app.get("/api/runs")
def runs() -> dict[str, Any]:
    return {"runs": STATE.runs.list()}


@app.get("/api/runs/{run_id}")
def run_detail(run_id: str) -> dict[str, Any]:
    rec = STATE.runs.get(run_id)
    if rec is None:
        raise HTTPException(404, "run not found")
    return rec


@app.get("/api/runs/{run_id}/export")
def run_export(run_id: str, format: str = "json") -> Response:
    rec = STATE.runs.get(run_id)
    if rec is None:
        raise HTTPException(404, "run not found")
    base = f"aegis_{rec['module']}_{run_id}"
    if format == "json":
        return Response(
            content=_json_bytes(rec), media_type="application/json",
            headers={"Content-Disposition":
                     f'attachment; filename="{base}.json"'})
    if format == "report":
        return PlainTextResponse(
            export_report(rec), media_type="text/markdown; charset=utf-8",
            headers={"Content-Disposition":
                     f'attachment; filename="{base}_report.md"'})
    if format == "csv":
        tables = export_tables(rec["module"], rec.get("result", {}))
        if not tables:
            raise HTTPException(404, "no tabular outputs for this module")
        if len(tables) == 1:
            name, csv_text = next(iter(tables.items()))
            return PlainTextResponse(
                csv_text, media_type="text/csv",
                headers={"Content-Disposition":
                         f'attachment; filename="{base}_{name}.csv"'})
        # multiple tables: each is fetched individually via
        # /api/runs/{id}/export/csv?table=<name>
        raise HTTPException(400, "multiple tables; fetch one via "
                                "/export/csv?table=<name>; available: "
                                + ", ".join(tables))
    raise HTTPException(400, "format must be json, csv or report")


@app.get("/api/runs/{run_id}/export/csv")
def run_export_csv(run_id: str, table: str) -> PlainTextResponse:
    rec = STATE.runs.get(run_id)
    if rec is None:
        raise HTTPException(404, "run not found")
    tables = export_tables(rec["module"], rec.get("result", {}))
    if table not in tables:
        raise HTTPException(404, "no such table; available: "
                                + ", ".join(tables))
    return PlainTextResponse(
        tables[table], media_type="text/csv",
        headers={"Content-Disposition":
                 f'attachment; filename="aegis_{rec["module"]}_{run_id}_{table}.csv"'})


def _json_bytes(rec: dict[str, Any]) -> bytes:
    import json
    return json.dumps(rec, indent=2).encode()


# ------------------------------------------------------------ samples

@app.get("/api/samples")
def samples() -> dict[str, Any]:
    out = []
    for name, s in SAMPLES.items():
        out.append({
            "name": name,
            "filename": s["filename"],
            "recommended_module": s["recommended_module"],
            "recommended_mapping": s["recommended_mapping"],
            "recommended_config": s.get("recommended_config", {}),
            "note": s["note"],
            "csv": s["csv"],
        })
    return {"samples": out}


@app.get("/api/samples/{name}/download")
def sample_download(name: str) -> PlainTextResponse:
    if name not in SAMPLES:
        raise HTTPException(404, "no such sample")
    return PlainTextResponse(
        SAMPLES[name]["csv"], media_type="text/csv",
        headers={"Content-Disposition":
                 f'attachment; filename="{SAMPLES[name]["filename"]}"'})


@app.post("/api/samples/{name}/load")
def sample_load(name: str) -> dict[str, Any]:
    if name not in SAMPLES:
        raise HTTPException(404, "no such sample")
    s = SAMPLES[name]
    record = _store_dataset(s["filename"], s["csv"].encode())
    report = inspection_report(record["dataset"], settings)
    report["compatibility"] = compatibility(record["dataset"])
    report["recommended"] = {
        "module": s["recommended_module"],
        "mapping": s["recommended_mapping"],
        "config": s.get("recommended_config", {}),
    }
    return report


@app.post("/api/synthetic")
async def synthetic(body: dict[str, Any]) -> dict[str, Any]:
    kind = body.get("kind")
    if kind not in ("orders", "trades", "tob"):
        raise HTTPException(400, "kind must be orders, trades or tob")
    rows = body.get("rows", 1000)
    seed = body.get("seed", 20260101)
    if not isinstance(rows, int) or not isinstance(seed, int):
        raise HTTPException(400, "rows and seed must be integers")
    raw = generate_synthetic(kind, rows, seed)
    record = _store_dataset(f"synthetic_{kind}_s{seed}.csv", raw)
    report = inspection_report(record["dataset"], settings)
    report["compatibility"] = compatibility(record["dataset"])
    report["synthetic"] = {
        "kind": kind, "rows": rows, "seed": seed,
        "note": "SYNTHETIC data generated deterministically in-process; "
                "NOT market data.",
    }
    return report


# ------------------------------------------------------------ static FE

_FRONTEND = Path(__file__).resolve().parent.parent / "frontend"
if (_FRONTEND / "index.html").is_file():
    app.mount("/", StaticFiles(directory=str(_FRONTEND), html=True),
              name="frontend")
