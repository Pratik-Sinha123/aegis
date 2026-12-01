# T2 Protocol Note — Binance Spot aggTrade (verified evidence record)

**Purpose:** the protocol reference for the T2 aggregate-trade adapter
(mission §3). Every fact below is labeled **VERIFIED** (observed live
against the venue from this environment, with the probe timestamp and
sample size) or **UNVERIFIED** (not relied upon by the implementation).
No protocol guarantee is invented.

**Probe date:** 2026-12-01 (UTC timestamps per fact). Probes used the
project's established public-data mirrors: REST `data-api.binance.vision`,
WS `data-stream.binance.vision:443` — the same hosts the frozen G4 stack
uses.

## Official documentation

* WS aggregate-trade stream:
  `https://developers.binance.com/docs/binance-spot-api-docs/web-socket-streams/aggregate-trade-streams`
* REST aggTrades endpoint:
  `https://developers.binance.com/docs/binance-spot-api-docs/rest-api/market-data-endpoints`

**Retrieval status: NOT RETRIEVABLE from this egress environment.** Both
pages returned HTTP 202 with a 0-byte body on 2026-12-01 (~09:44 UTC).
The URLs are recorded as the authoritative reference and MUST be
re-verified when reachable; nothing below claims to quote them. All
field semantics the adapter relies on were instead **verified live**
against the venue (next section) — a weaker but honest evidence class:
schema and behavior observed on real responses, at the stated sample
sizes. Sampling does not establish delivery guarantees; the adapter
enforces sequencing itself at runtime instead of assuming any.

## VERIFIED — live-observed facts

### REST `/api/v3/aggTrades` (probe 09:44:00Z, limit=3, BTCUSDT)

* HTTP 200, body = JSON array of rows. Row keys in JSON order:
  `a, p, q, f, l, T, m, M`.
* Types: `a`, `f`, `l`, `T` JSON integers; `p`, `q` decimal STRINGS
  (e.g. `"61183.67000000"`, `"0.00016000"`); `m`, `M` booleans.
* Observed sample row: `{"a":4138186948,"p":"61183.67000000",
  "q":"0.00016000","f":6936339241,"l":6936339241,
  "T":1796118236877,"m":false,"M":true}`.
* The 3 fetched rows' `a` ids were strictly increasing in response
  order **in this sample** (4138186948, 49, 50). Sample-only; not a
guarantee claim.
* `f <= l` in every observed row.
* `M` is present but NOT relied upon (ignored by the adapter).

### REST `fromId` (probe 09:44:00Z, single query)

* `fromId=4138186948&limit=3` returned ids `4138186948, 49, 50` — the
  response **starts exactly at the requested id** (single observation;
  the adapter re-validates every returned id and never trusts this
  behavior blindly).
* `startTime` parameter accepted (single probe).

### REST edge responses (probe 10:07:01Z)

* `fromId` beyond the latest trade (99999999999): **HTTP 200 with an
  EMPTY array** — the empty-response case is real and handled.
* Bad symbol: **HTTP 400** with `{"code":-1121,"msg":"Invalid symbol."}`.

### WS `/ws/btcusdt@aggTrade` (probe 09:49:08Z, 4 frames)

* Handshake `HTTP/1.1 101 Switching Protocols` on
  `data-stream.binance.vision:443` (TLS; port 9443 remains the
  documented default, as in G4).
* Frame payload keys in JSON order: `e, E, s, a, p, q, f, l, T, m, M`,
  with `e = "aggTrade"` and `s = "BTCUSDT"`. All REST row fields
  (`a,p,q,f,l,T,m`) are present in the WS payload — the same trade
  fields, plus the stream envelope `e/E/s`.
* The 4 frames' `a` ids were strictly increasing in delivery order in
  this sample (4138190863–66). Sample-only observation.
* Underlying-id ranges `[f,l]` of length 1, 2, 43, 8 were observed — an
  aggTrade can cover MANY underlying trades.
* `E` vs `T`: distinct fields, both preserved. Observed `E >= T` in
  4/4 frames (equal ×3, `E = T + 1 ms` ×1). No general ordering between
  `E` and `T` is claimed.
* `m` observed both `true` and `false` across the sample.

### Instrument metadata — `/api/v3/exchangeInfo` (probe 10:11:28Z)

| Symbol | Status | tickSize | LOT stepSize | minQty | maxQty | precision |
| --- | --- | --- | --- | --- | --- | --- |
| BTCUSDT | TRADING | 0.01 | 0.00001 | 0.00001 | 9000 | 8/8 |
| ETHUSDT | TRADING | 0.01 | 0.0001 | 0.0001 | 9000 | 8/8 |

In the project's scaled-integer domain (price_scale=8, qty_scale=8,
matching the G4 driver convention): tick = 1,000,000 scaled price units;
BTCUSDT lot step = 1,000; ETHUSDT lot step = 10,000; maxQty = 9e11 lots;
maxPrice (1,000,000) = 1e14 ticks — all within int64.

### ID spaces are disjoint (VERIFIED numerically)

* aggTrade ids: 9–10 digit magnitude (~4.13e9 in probes).
* Underlying trade ids (`f/l`): different magnitude (~6.94e9).
* Depth update ids (`U/u`): 5-digit magnitude in the committed G4 live
  runs (evidence/g4-live-run-20261130T090351Z, L2≈47470).

Three disjoint sequence spaces. **No join, no shared event sequence, no
exact cross-stream ordering** — the T1-review alignment-uncertainty
class (M4_DATA_REQUIREMENTS §5) applies to everything downstream.

## Field mapping relied upon by T2

| Venue field | Meaning (as implemented) | Evidence class |
| --- | --- | --- |
| `e` | stream event type, must equal `aggTrade` (WS only) | VERIFIED live (4 frames) |
| `s` | symbol, must equal the stream's configured symbol | VERIFIED live |
| `a` | aggregate trade id — the per-symbol sequencing key | VERIFIED live (int) |
| `p` | price, decimal string → integer ticks (scale 8), tick-multiple checked | VERIFIED live (string) |
| `q` | quantity, decimal string → integer lots (scale 8), lot-step-multiple checked, > 0 required | VERIFIED live (string) |
| `f`/`l` | first/last UNDERLYING trade id covered; `f <= l` enforced | VERIFIED live |
| `T` | venue TRADE time (ms) | VERIFIED live (int) |
| `E` | venue EVENT time (ms) — distinct clock, preserved separately (WS) | VERIFIED live (int) |
| `m` | "buyer is maker" → aggressor side: `m=true` ⇒ SELL aggressed; `m=false` ⇒ BUY aggressed | field name VERIFIED live (bool); the is-buyer-maker reading is the documented semantics — recorded here, re-verify against the docs page when reachable |
| `M` | present, ignored | VERIFIED live |

Aggressor side comes ONLY from `m`, never from a tick-rule or price
movement. Both `m` values were observed live; unit tests cover both.

## Aggregation semantics — what is and is NOT claimed

An aggTrade payload exposes exactly ONE price and ONE total quantity
plus the underlying-id range `[f, l]`. Observed ranges span multiple
underlying trades (up to 43 in the 4-frame sample). Therefore:

* An aggTrade is a single-price aggregate print; by payload construction
  it cannot span price levels (one `p` per aggregate).
* Whether the covered underlying trades share anything beyond the
  aggregate (same taker order, same direction) is **NOT observable** from
  this stream. T2 and all M4 downstream consumers must treat an aggTrade
  as "executed volume at one price in one event", never as one complete
  taker order across levels.

## UNVERIFIED — explicitly not relied upon

* **Delivery guarantees** (ordering, duplication, at-least-once, 24 h
  connection lifetime): docs unreachable; samples do not establish them.
  The TradeSequencer detects duplicates and gaps itself at runtime and
  fails closed.
* **REST `limit` boundary** (1000/1001): the probe attempt produced no
  output (timed out). The adapter uses a conservative default page size
  of **500** (configurable) and validates the row count returned.
* **Rate-limit weights**: no `X-MBX-USED-WEIGHT-1M` header was observed
  on the mirror's responses in these probes. The adapter does not rely
  on any weight number; it reuses the frozen retry/backoff ladder
  (429 `Retry-After` honored) and keeps request volume low.
* Any guarantee about WS/REST overlap coverage: overlap is deduplicated
  by id at runtime, never assumed.

## Local receive time

Local receive timestamps are diagnostic-only (sidecar), never part of
the canonical T record — identical exchange-event replay must produce
identical canonical logs regardless of receive times (mission §6).

— End of T2_PROTOCOL_NOTE.md (v1.0).