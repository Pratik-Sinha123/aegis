# AEGIS Playground — Quantitative Execution & Market Simulation Playground

An interactive web application over the audited AEGIS C++20 engines.
Upload your own CSV/JSON market data, inspect it, map it to an engine
module, configure parameters, execute the **real compiled engines**, and
explore and export the results.

This is a functional product, not a landing page. Every number it shows
is computed by the same frozen binaries that pass the repository's 28/28
test suite — nothing is simulated at the web layer.

## What you can do with it

The workflow is **Upload → Inspect → Map → Configure → Execute → Explore →
Export**:

* Upload a `.csv` / `.json` / `.jsonl` file (≤ 20 MB, ≤ 200k rows), or load
  a bundled sample, or generate synthetic data at scale.
* Inspect what the data actually contains: per-column types, missing
  values, duplicates, numeric ranges, timestamp formats, preview rows,
  and schema findings.
* See exactly which AEGIS modules the dataset is compatible with — and
  the specific reason when it is not (missing columns, wrong types).
* Map your column names to canonical engine fields with explicit integer
  scaling; dry-run the exact engine request before executing.
* Execute on the real engine; the response is the engine's own output
  (fills, ledgers, book levels, trace lines, latency draws).
* Explore module-specific views: book ladders, gap/backfill recovery
  timelines, scheduler trace with replay-identical digest, latency
  histograms with percentile stats.
* Export the full run record as JSON, a human-readable Markdown report,
  or per-table CSV.

## Quick start (local, no Docker)

```bash
# 1. build the engine binary (frozen CMake target)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target aegis_play -j

# 2. install the backend
cd webapp/backend
pip install -r requirements.txt

# 3. run
AEGIS_PLAY_BIN=$PWD/../../build/aegis_play uvicorn app:app --port 8000
# open http://localhost:8000
```

If `AEGIS_PLAY_BIN` is unset, the backend finds the binary in common build
dirs, and as a last resort performs the same scratch CMake build itself.

## Quick start (Docker)

```bash
docker compose -f webapp/docker-compose.yml up --build -d
# open http://localhost:8000
```

Deploying publicly? See [DEPLOY.md](DEPLOY.md) — step-by-step for
Render (no credit card) and a VPS, with the access-token checklist.

The image is multi-stage: stage 1 compiles the C++ engines with the frozen
`CMakeLists.txt` (including a build-time smoke test of `aegis_play`), stage
2 is a slim Python runtime. Run records persist in the `aegis-data`
volume.

## Architecture

```
 browser (vanilla ES-module SPA, no build step)
     │  fetch /api/*
     ▼
 FastAPI (app.py)          — routing, validation, formatting ONLY
     ├─ ingest.py            — parse + profile CSV/JSON
     ├─ mapping.py           — column mapping, compatibility, request build
     ├─ engine.py            — subprocess execution + run store + exports
     ├─ samples.py           — labeled SYNTHETIC samples + generator
     └─ config.py            — binary discovery, limits, env overrides
     │  stdin JSON / stdout JSON
     ▼
 aegis_play (C++, src/play_cli.cpp — thin binding, no engine logic)
     │
     ▼
 frozen engines: order book · matching · L2 sync · T2 sequencing ·
                  T3 scheduler + latency model
```

Deliberate design rules:

* **No engine logic is re-implemented in Python.** The web layer converts
  data and formats results; semantics live only in the audited C++.
* **No engine source, semantics, or tests were modified** to build this
  (full `ctest` still passes 28/28 on the productized tree).
* **Fail-closed honesty.** Unsupported data, ambiguous timestamps, or
  missing columns produce explicit errors, never silent defaults.

## The five modules

| id | engine | what it really does | what it is NOT |
|---|---|---|---|
| `match` | M1 order book + M2 matching | replay limit/market/ioc/fok orders with four-term accounting, fees, self-trade prevention; exact fills and resting book | not a PnL backtester, not an alpha claim, no venue realism beyond the frozen model |
| `trades` | T2 aggTrade sequencer | sequence id-gap detection with fail-closed REST backfill recovery and duplicate handling | not a trade analytics service; it models the sequencing contract, not market impact |
| `l2` | M3 L2 sync | snapshot + diff processing with the frozen fail-closed sync state machine (init → syncing → live/invalid) | not a live exchange feed; no connectivity, replay only |
| `sched` | T3 EventScheduler | deterministic event scheduling with a content digest and a replay check that proves bit-identical replays | not a general simulation framework |
| `latency` | T3 LatencyModel | sampling of configurable discrete latency distributions, reproducible per (config, seed) | figures are SIMULATED distributions, not measurements; the site labels this everywhere |

## API (summary)

| method & path | purpose |
|---|---|
| `GET /api/health` | liveness + engine binary status + limits |
| `GET /api/modules` | module catalog (fields, config schema, honest scope) |
| `POST /api/upload` | upload file → full inspection + compatibility |
| `GET /api/datasets/{id}` | re-fetch inspection report |
| `POST /api/datasets/{id}/validate` | dry run: exact engine request, no execution |
| `POST /api/runs` | execute on the real engine → run record |
| `GET /api/runs/{id}` | run detail |
| `GET /api/runs/{id}/export?format=json\|report\|csv` | exports (csv takes `&table=` when multiple tables) |
| `GET /api/samples` · `POST /api/samples/{name}/load` · `GET /api/samples/{name}/download` | bundled SYNTHETIC samples |
| `POST /api/synthetic` | deterministic synthetic generator (orders/trades/tob) |

Interactive docs are served at `/docs` (FastAPI auto-generated).

## Safety limits (env vars)

| variable | default | meaning |
|---|---|---|
| `AEGIS_PLAY_BIN` | auto-discover | path to the `aegis_play` binary |
| `AEGIS_DATA_DIR` | `/tmp/aegis-playground` | run-store + dataset scratch root (ephemeral by design) |
| `AEGIS_MAX_UPLOAD_BYTES` | `20971520` | upload size cap |
| `AEGIS_MAX_ROWS` | `200000` | dataset row cap |
| `AEGIS_MAX_ORDERS` / `AEGIS_MAX_EVENTS` | `100000` / `50000` | per-run event caps |
| `AEGIS_SUBPROCESS_TIMEOUT_S` | `30` | engine subprocess timeout |
| `AEGIS_MAX_LIVE_RUNS` | `200` | in-memory + on-disk run cap (LRU) |
| `AEGIS_ACCESS_TOKEN` | *(unset)* | when set, all `/api/*` except `/api/health` require this token (`X-Access-Token` header, or `?token=` for browser downloads). **Set this for any public deployment.** |
| `AEGIS_MAX_CONCURRENT_RUNS` | `2` | simultaneous engine subprocesses; excess requests get HTTP 429 |

Engine runs are short-lived subprocesses with hard timeouts and size
caps; uploads and run records are bounded and ephemeral.

## Verification evidence

* Full `ctest`: **28/28 passed** on the productized tree (frozen contract
  intact — engine sources untouched).
* Backend API tests: **20/20** (`webapp/backend/tests/`, incl. the
  public-exposure security suite: traversal rejection, file-type gate,
  and a live token-gate test against a real uvicorn process), every
  assertion checked against real `aegis_play` output (e.g. T2 gap→REST
  backfill→dedup ledger, match invariants, latency stats).
* Live HTTP e2e: **15/15** — real uvicorn process, browser-equivalent
  requests end-to-end: upload → inspect → validate → execute → export
  (JSON/report/CSV) for multiple modules, plus error paths.
* Dockerfile smoke-test command verified against the real binary locally
  (Docker itself was not available in the authoring environment; the
  image build is expected to work on any Docker ≥ 20 host and is the one
  step that has not been executed here).

## Public-exposure security

The playground was built as a single-user demo; the following controls
make it safe to expose on the internet:

* **Token gate** — set `AEGIS_ACCESS_TOKEN` and every API call except
  `/api/health` requires it (constant-time compare, header or `?token=`
  for downloads). The frontend prompts once and remembers it. Health stays
  public for monitoring but hides internal filesystem paths when gated.
* **Path safety** — every id that reaches a filesystem path (`run_id`)
  is strictly validated as 12 hex chars before use; traversal sequences
  are rejected outright (regression-tested).
* **File-type gate** — uploads accept only `.csv/.tsv/.json/.jsonl/.txt`;
  executables, archives and HTML are rejected with 400.
* **No shell, fixed argv** — the only subprocess ever spawned is the
  prebuilt `aegis_play` binary with a fixed command word and JSON on
  stdin; user input never reaches `shell=True`, argv, or a path.
* **Bounded execution** — upload size, row counts, per-run event caps,
  subprocess timeout, run-store LRU, and a concurrency semaphore (429
  when saturated). Engine subprocesses run in worker threads so one
  long run cannot block the API.
* **Isolated, ephemeral storage** — datasets/runs live under
  `AEGIS_DATA_DIR` with generated ids, never inside the app tree.

It is still a small single-process demo service: for a serious public
deployment put it behind TLS and rate limiting at the proxy as well.

## Honest limitations

* **Authentication is optional and token-based.** Local/single-user use
  works without it (default). For public exposure, set
  `AEGIS_ACCESS_TOKEN` — the app then gates all API routes — and prefer
  adding TLS + proxy-level rate limits in front.
* **Ephemeral uploads.** Datasets live in the API process memory (raw copy
  on disk under `AEGIS_DATA_DIR`); they vanish on restart. Run records
  survive on disk, capped by `AEGIS_MAX_LIVE_RUNS`.
* **Single uvicorn worker** is sufficient (engine work is subprocessed),
  but a public deployment may want a reverse proxy for TLS/rate limits.
* **Latency module figures are simulated distributions**, clearly labeled
  in the UI and API responses (`simulated: true`).
* **Bundled samples are synthetic** and labeled as such everywhere; the
  generator never emits market data.
* **No profitability, HFT, or live-trading claims** are made anywhere. The
  playground demonstrates verified infrastructure semantics, nothing
  else.

## Deploying for real (owner actions)

The code, tests, and container config are ready; the remaining steps
require host credentials the repository does not contain:

1. Push this repository to a remote (`git remote add origin <url> && git
   push -u origin main`).
2. Provision any host with Docker ≥ 20 (a 1-2 GB VPS is ample — the engine
   binaries are small and runs are capped).
3. On the host: `git clone <url> && docker compose -f webapp/docker-compose.yml up --build -d`.
4. Put TLS + access control in front. Minimal example with Caddy:

   ```
   play.example.com {
     reverse_proxy 127.0.0.1:8000
   }
   ```

   For a recruiters-facing deployment, basic auth or a VPN/Tailscale
   layer is recommended before going fully public.
5. Verify: `curl -s https://host/api/health` → `engine_ready: true`, then
   run one sample end-to-end in the browser.
