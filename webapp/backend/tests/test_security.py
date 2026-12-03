"""AEGIS Playground public-exposure security tests.

Covers the hardening added for public deployment:
  1. run_id path-traversal is impossible (strict 12-hex validation
     before ANY filesystem path use in RunStore.get)
  2. upload rejects non-data file types
  3. with AEGIS_ACCESS_TOKEN set, the API is token-gated (401 without,
     200 with header; ?token= works for downloads; /api/health stays
     public and hides internal paths)

The auth-gate test runs its own uvicorn subprocess so the token env var
does not leak into the module-level app imported by test_api.py.
"""

import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import httpx
import pytest
from fastapi.testclient import TestClient

os.environ.setdefault("AEGIS_PLAY_BIN", "/tmp/pg-build/aegis_play")
os.environ.setdefault("AEGIS_DATA_DIR", tempfile.mkdtemp(prefix="aegis-sec-"))

from app import app  # noqa: E402
from engine import RunStore  # noqa: E402


@pytest.fixture(scope="module")
def client():
    with TestClient(app) as c:
        yield c


# ------------------------------------------------- 1. path traversal

def test_runstore_rejects_traversal_ids():
    rs = RunStore(Path(tempfile.mkdtemp(prefix="runs-")), 10)
    for bad in ("", "../../etc/passwd", "../" + "a" * 9,
                "..\\evil\\file", "abcdefabcdefg",  # 13 chars
                "ABCDEFABCDEF",                      # not hex
                "./runs/abc", "..%2f..%2f", "-", "...", None):
        assert rs.get(bad) is None, f"traversal id not rejected: {bad!r}"


def test_runstore_accepts_only_generated_shape(tmp_path):
    rs = RunStore(tmp_path, 10)
    # a well-formed but nonexistent id must return None WITHOUT raising
    assert rs.get("0123456789ab") is None


# ------------------------------------------------- 2. file types

def test_upload_rejects_binary_extensions(client):
    for name, payload in (
        ("malware.exe", b"MZ\x90\x00"),
        ("script.sh", b"#!/bin/sh\nid\n"),
        ("archive.zip", b"PK\x03\x04"),
        ("page.html", b"<html><script>alert(1)</script>"),
    ):
        r = client.post(
            "/api/upload", files={"file": (name, payload, "application/octet-stream")})
        assert r.status_code == 400, name


def test_upload_accepts_data_extensions(client):
    csv_data = b"a,p,q\n1,10.5,2\n2,10.7,1\n"
    for name in ("t.csv", "T.CSV", "t.txt", "t.tsv", "t.jsonl"):
        r = client.post("/api/upload", files={"file": (name, csv_data, "text/csv")})
        assert r.status_code == 200, name


# ------------------------------------------------- 3. auth gate (subprocess)

def test_token_gate_live():
    """Spawn uvicorn with AEGIS_ACCESS_TOKEN; verify the gate."""
    env = dict(os.environ,
               AEGIS_ACCESS_TOKEN="testtoken-XYZ",
               AEGIS_DATA_DIR=tempfile.mkdtemp(prefix="aegis-auth-"),
               PYTHONDONTWRITEBYTECODE="1")
    log = open(tempfile.NamedTemporaryFile(suffix=".log", delete=False).name, "w")
    p = subprocess.Popen(
        [sys.executable, "-m", "uvicorn", "app:app",
         "--host", "127.0.0.1", "--port", "8124"],
        env=env, stdout=log, stderr=log, start_new_session=True)
    try:
        base = "http://127.0.0.1:8124"
        for _ in range(40):
            try:
                if httpx.get(base + "/api/health", timeout=2).status_code == 200:
                    break
            except Exception:
                pass
            time.sleep(0.5)
        else:
            raise RuntimeError("auth test server did not start")

        # health is public even when gated
        h = httpx.get(base + "/api/health").json()
        assert h["ok"] and h["engine_ready"]
        # internal binary path must NOT be leaked in gated mode
        assert h["engine_binary"] == "available"
        assert "/" not in h["engine_binary"]

        # samples blocked without token
        r = httpx.get(base + "/api/samples")
        assert r.status_code == 401
        # wrong token blocked
        r = httpx.get(base + "/api/samples",
                     headers={"X-Access-Token": "wrong"})
        assert r.status_code == 401
        # right header works
        r = httpx.get(base + "/api/samples",
                     headers={"X-Access-Token": "testtoken-XYZ"})
        assert r.status_code == 200
        # query param works for browser downloads
        r = httpx.get(base + "/api/samples/orders/download?token=testtoken-XYZ")
        assert r.status_code == 200 and "seq," in r.text
        # upload requires the token too
        r = httpx.post(base + "/api/upload",
                       files={"file": ("t.csv", b"a,p\n1,2\n", "text/csv")})
        assert r.status_code == 401
        r = httpx.post(base + "/api/upload",
                       files={"file": ("t.csv", b"a,p\n1,2\n", "text/csv")},
                       headers={"X-Access-Token": "testtoken-XYZ"})
        assert r.status_code == 200
        # static frontend stays public (it is only the app shell, no data)
        assert httpx.get(base + "/").status_code == 200
        assert httpx.get(base + "/app.js").status_code == 200
    finally:
        p.terminate()
        try:
            p.wait(timeout=5)
        except Exception:
            p.kill()
        log.close()
