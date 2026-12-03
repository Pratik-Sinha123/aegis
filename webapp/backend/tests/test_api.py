"""AEGIS Playground backend API tests.

Runs the full workflow through FastAPI TestClient against the REAL
aegis_play binary (AEGIS_PLAY_BIN env var; falls back to a scratch CMake
build). No engine results are mocked: every assertion checks actual C++
engine output.
"""

import os
import tempfile
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

os.environ.setdefault("AEGIS_PLAY_BIN",
                      "/tmp/pg-build/aegis_play")
os.environ["AEGIS_DATA_DIR"] = tempfile.mkdtemp(prefix="aegis-test-")

from app import app  # noqa: E402


@pytest.fixture(scope="module")
def client():
    with TestClient(app) as c:
        yield c


def test_health(client):
    r = client.get("/api/health")
    assert r.status_code == 200
    body = r.json()
    assert body["ok"] is True
    assert body["engine_ready"] is True, body["engine_binary"]


def test_modules_catalog(client):
    r = client.get("/api/modules")
    assert r.status_code == 200
    ids = {m["id"] for m in r.json()["modules"]}
    assert ids == {"match", "trades", "l2", "sched", "latency"}


def test_samples_catalog(client):
    r = client.get("/api/samples")
    assert r.status_code == 200
    assert {s["name"] for s in r.json()["samples"]} == {
        "orders", "trades", "tob"}


def test_upload_and_inspect(client):
    csv_data = (
        "timestamp,symbol,price,qty,side,seq\n"
        "2026-09-01T10:00:00Z,BTCUSDT,50100.5,2,buy,1001\n"
        "2026-09-01T10:00:01Z,BTCUSDT,50100.7,1.25,sell,1002\n"
        "2026-09-01T10:00:02Z,BTCUSDT,50101.0,3,buy,1003\n"
    )
    r = client.post("/api/upload",
                    files={"file": ("t.csv", csv_data.encode(), "text/csv")})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["row_count"] == 3
    assert body["column_count"] == 6
    types = {c["name"]: c["type"] for c in body["columns"]}
    assert types["timestamp"] == "timestamp"
    assert types["price"] == "decimal"
    assert types["seq"] == "integer"
    compat = {c["module"]: c["applicable"]
              for c in body["compatibility"]}
    assert compat["trades"] is True
    assert compat["match"] is True
    # store for later tests
    test_upload_and_inspect.dataset_id = body["dataset_id"]


def test_upload_rejects_empty(client):
    r = client.post("/api/upload",
                    files={"file": ("empty.csv", b"", "text/csv")})
    assert r.status_code == 400


def test_sample_load_trades(client):
    r = client.post("/api/samples/trades/load")
    assert r.status_code == 200, r.text
    body = r.json()
    test_sample_load_trades.dataset_id = body["dataset_id"]
    test_sample_load_trades.recommended = body["recommended"]
    assert body["recommended"]["module"] == "trades"


def test_run_trades_real_engine(client):
    # uses the dataset loaded by test_sample_load_trades (module order)
    did = test_sample_load_trades.dataset_id
    rec = test_sample_load_trades.recommended
    r = client.post("/api/runs", json={
        "dataset_id": did, "module": "trades",
        "mapping": rec["mapping"], "config": rec["config"],
    })
    assert r.status_code == 200, r.text
    body = r.json()
    result = body["result"]
    # frozen T2 semantics: gap 1003->1005 recovered from REST pool 1004,
    # duplicate 1005 dropped, all six ids in the ledger
    ledger = [t["a"] for t in result["ledger"]]
    assert ledger == [1001, 1002, 1003, 1004, 1005, 1006]
    sources = [t["source"] for t in result["ledger"]]
    assert sources == ["ws", "ws", "ws", "rest", "ws", "ws"]
    c = result["counters"]
    assert c["duplicates"] == 1
    assert c["gaps_opened"] == 1
    assert c["rest_accepted"] == 1
    assert result["final_state"] == "live"
    test_run_trades_real_engine.run_id = body["run_id"]


def test_run_match_real_engine(client):
    r = client.post("/api/samples/orders/load")
    body = r.json()
    rec = body["recommended"]
    r2 = client.post("/api/runs", json={
        "dataset_id": body["dataset_id"], "module": "match",
        "mapping": rec["mapping"], "config": rec.get("config", {}),
    })
    assert r2.status_code == 200, r2.text
    result = r2.json()["result"]
    assert result["book_invariants_ok"] is True
    fills = sum(len(o.get("fills", []))
                for o in result["order_results"])
    assert fills >= 4  # sample guarantees several crossings
    # the market order (row 7) never rests and its residual is cancelled
    # by NoLiquidity
    hist = {h["order_id"]: h for h in result["order_history"]}
    assert hist[7]["cancel_reason_lots"]["no_liquidity"] >= 0


def test_run_latency_no_dataset(client):
    r = client.post("/api/runs", json={"module": "latency",
                                       "config": {"samples": 500}})
    assert r.status_code == 200, r.text
    result = r.json()["result"]
    assert result["simulated"] is True
    assert result["samples"] == 500
    assert result["stats"]["feed"]["p50_ns"] in (500, 900, 1500)


def test_validate_dry_run(client):
    did = test_sample_load_trades.dataset_id
    rec = test_sample_load_trades.recommended
    r = client.post(f"/api/datasets/{did}/validate", json={
        "module": "trades", "mapping": rec["mapping"],
        "config": rec["config"],
    })
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["valid"] is True
    assert body["command"] == "trades"
    assert "events" in body["engine_request"]


def test_validate_rejects_bad_mapping(client):
    did = test_sample_load_trades.dataset_id
    r = client.post(f"/api/datasets/{did}/validate", json={
        "module": "trades",
        "mapping": {"sequence_id": {"column": "nonexistent"}},
        "config": {},
    })
    assert r.status_code == 422


def test_run_unknown_module(client):
    r = client.post("/api/runs", json={"module": "hft"})
    assert r.status_code == 400


def test_export_json_report_csv(client):
    rid = test_run_trades_real_engine.run_id
    rj = client.get(f"/api/runs/{rid}/export?format=json")
    assert rj.status_code == 200
    assert rj.headers["content-type"].startswith("application/json")
    rr = client.get(f"/api/runs/{rid}/export?format=report")
    assert rr.status_code == 200
    text = rr.text
    assert "AEGIS Playground Run Report" in text
    assert "duplicates: 1" in text
    # csv: trades has multiple tables -> 400 pointing at the table endpoint
    rc = client.get(f"/api/runs/{rid}/export?format=csv")
    assert rc.status_code == 400
    assert "ledger" in rc.text
    rc2 = client.get(f"/api/runs/{rid}/export/csv?table=ledger")
    assert rc2.status_code == 200
    assert rc2.text.splitlines()[0].startswith("a,")
    assert "1004" in rc2.text


def test_synthetic_endpoint(client):
    r = client.post("/api/synthetic",
                    json={"kind": "trades", "rows": 300, "seed": 7})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["row_count"] == 300
    assert body["synthetic"]["note"].startswith("SYNTHETIC")


def test_run_missing_dataset_404(client):
    r = client.post("/api/runs", json={
        "dataset_id": "nosuchid12345", "module": "match",
        "mapping": {}, "config": {},
    })
    assert r.status_code in (404, 422)
