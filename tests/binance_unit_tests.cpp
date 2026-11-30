// M3 LIVE connector unit tests (docs/M3_LIVE_DESIGN.md G1).
//
// Parser tests for the strict JSON subset and both Binance message
// shapes, plus one fully hand-computed connector session over a
// synthetic transport: cover/apply, stale, duplicate, drop→gap→resync,
// rejected-frame sentinel, disconnect/reconnect, finalize anchor, and
// exact final counters, log structure and trace structure.

#include "aegis/binance.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace aegis;

namespace {

int g_failed = 0;
int g_cases = 0;

#define CHECK(cond, name)                                 \
  do {                                                    \
    ++g_cases;                                            \
    if (cond) {                                           \
      std::printf("PASS %s\n", name);                    \
    } else {                                              \
      std::printf("FAIL %s (line %d)\n", name, __LINE__); \
      ++g_failed;                                         \
    }                                                     \
  } while (0)

bool json_ok(const std::string& s, JsonValue* v) {
  std::string err;
  return json_parse(s, v, &err);
}

bool json_bad(const std::string& s) {
  JsonValue v;
  std::string err;
  return !json_parse(s, &v, &err) && !err.empty();
}

std::uint64_t json_num(const JsonValue& o, const std::string& k) {
  for (const auto& [key, v] : o.obj)
    if (key == k) return v.num_v;
  return 0;
}

std::vector<std::string> read_lines(const std::string& path) {
  std::ifstream in(path);
  std::vector<std::string> out;
  std::string line;
  while (std::getline(in, line)) out.push_back(line);
  return out;
}

// -------------------------------------------------------------- helpers

struct Truth {
  std::map<PriceTicks, QuantityLots> bids;
  std::map<PriceTicks, QuantityLots> asks;
  std::uint64_t last_u = 0;
};

class TruthSource : public SnapshotSource {
 public:
  explicit TruthSource(Truth* t) : t_(t) {}
  FeedSnapshot fetch_snapshot() override {
    FeedSnapshot s;
    s.last_update_id = t_->last_u;
    for (const auto& [p, q] : t_->bids) s.bids.push_back(L2Level{p, q});
    for (const auto& [p, q] : t_->asks) s.asks.push_back(L2Level{p, q});
    return s;
  }
 private:
  Truth* t_;
};

// ticks/lots -> venue decimal string, e.g. (1004, 2) -> "10.04".
std::string fmt_decimal(std::int64_t v, int scale) {
  const std::uint64_t mag =
      v < 0 ? static_cast<std::uint64_t>(-v) : static_cast<std::uint64_t>(v);
  std::uint64_t p = 1;
  for (int i = 0; i < scale; ++i) p *= 10;
  std::uint64_t fr = mag % p;
  std::string frac;
  for (int i = 0; i < scale; ++i) {
    frac.push_back(static_cast<char>('0' + fr % 10));
    fr /= 10;
  }
  std::string rev(frac.rbegin(), frac.rend());
  std::string out = std::to_string(mag / p);
  if (scale > 0) out += "." + rev;
  return out;
}

using Lvl = std::pair<std::int64_t, std::int64_t>;

std::string levels_json(const std::vector<Lvl>& ls, const BinanceConfig& cfg) {
  std::string out = "[";
  for (std::size_t i = 0; i < ls.size(); ++i) {
    if (i != 0) out += ",";
    out += "[\"" + fmt_decimal(ls[i].first, cfg.price_scale) + "\",\"" +
           fmt_decimal(ls[i].second, cfg.qty_scale) + "\"]";
  }
  out += "]";
  return out;
}

std::string frame(std::uint64_t U, std::uint64_t u, const std::vector<Lvl>& b,
                  const std::vector<Lvl>& a, const BinanceConfig& cfg,
                  std::uint64_t E, const char* sym = "TESTUSDT") {
  return "{\"e\":\"depthUpdate\",\"E\":" + std::to_string(E) +
         ",\"s\":\"" + sym + "\",\"U\":" + std::to_string(U) +
         ",\"u\":" + std::to_string(u) + ",\"b\":" + levels_json(b, cfg) +
         ",\"a\":" + levels_json(a, cfg) + "}";
}

// ------------------------------------------------------------- json tests

void json_tests() {
  {
    JsonValue v;
    CHECK(json_ok("{}", &v) && v.type == JsonValue::Type::Object, "JsonEmptyObject");
  }
  {
    JsonValue v;
    CHECK(json_ok("[1,2,3]", &v) && v.arr.size() == 3 && v.arr[2].num_v == 3,
          "JsonArrayNumbers");
  }
  {
    JsonValue v;
    CHECK(json_ok("18446744073709551615", &v) && v.num_v == 18446744073709551615ULL,
          "JsonUint64Max");
  }
  {
    JsonValue v;
    const bool ok = json_ok("{\"n\":4294967296,\"t\":true,\"f\":false,\"z\":null}", &v);
    CHECK(ok && v.type == JsonValue::Type::Object &&
              json_num(v, "n") == 4294967296ULL,
          "JsonNumberBoolNull");
  }
  {
    JsonValue v;
    CHECK(json_ok("\"\\u00e9\\ud83d\\ude00\"", &v), "JsonSurrogatePairEscape");
  }
  {
    JsonValue v;
    CHECK(json_ok("{\"dup\":1,\"dup\":2}", &v), "JsonDuplicateKeysParsed");
  }
  CHECK(json_bad(""), "JsonRejectEmpty");
  CHECK(json_bad("1.5"), "JsonRejectFraction");
  CHECK(json_bad("-1"), "JsonRejectNegative");
  CHECK(json_bad("2e3"), "JsonRejectExponent");
  CHECK(json_bad("01"), "JsonRejectLeadingZero");
  CHECK(json_bad("{} {}"), "JsonRejectTrailingGarbage");
  CHECK(json_bad("[1,,2]"), "JsonRejectDoubleComma");
  CHECK(json_bad("{\"a\":}"), "JsonRejectMissingValue");
  CHECK(json_bad("\"abc"), "JsonRejectUnterminatedString");
  CHECK(json_bad("\"\\ud800\""), "JsonRejectLoneSurrogate");
  CHECK(json_bad("tru"), "JsonRejectBadLiteral");
  CHECK(json_bad("[\"\\q\"]"), "JsonRejectBadEscape");
  {
    std::string deep;
    for (int i = 0; i < 70; ++i) deep += "[";
    deep += "1";
    for (int i = 0; i < 70; ++i) deep += "]";
    CHECK(json_bad(deep), "JsonRejectDeepNesting");
  }
  CHECK(json_bad("18446744073709551616"), "JsonRejectNumberOverflow");
}

// ------------------------------------------------------- message parsing

void message_tests() {
  const BinanceConfig cfg{"TESTUSDT", 2, 3};

  {
    const std::string raw =
        "{\"e\":\"depthUpdate\",\"E\":1672515802134,\"s\":\"TESTUSDT\",\"U\":157,"
        "\"u\":160,\"b\":[[\"10.04\",\"0.030\"],[\"9.50\",\"0\"]],"
        "\"a\":[[\"10.05\",\"1.500\"]]}";
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(raw, cfg, &ev) == BinanceFrameError::Ok,
          "FrameValid");
    CHECK(ev.E == 1672515802134ULL && ev.U == 157 && ev.u == 160,
          "FrameIdsAndEventTime");
    CHECK(ev.bids.size() == 2 && ev.bids[0].price == 1004 &&
              ev.bids[0].qty == 30 && ev.bids[1].price == 950 &&
              ev.bids[1].qty == 0,
          "FrameScaledLevelsAndZeroQty");
    CHECK(ev.asks.size() == 1 && ev.asks[0].price == 1005 &&
              ev.asks[0].qty == 1500,
          "FrameAskScaled");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":5,\"u\":6,"
              "\"b\":[],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::Ok,
          "FrameEmptySides");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"trade\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":5,\"u\":6,"
              "\"b\":[],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::NotDepthUpdate,
          "FrameRejectWrongEventType");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"BTCUSDT\",\"U\":5,\"u\":6,"
              "\"b\":[],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::WrongSymbol,
          "FrameRejectWrongSymbol");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"u\":6,"
              "\"b\":[],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::MissingField,
          "FrameRejectMissingU");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":5,"
              "\"u\":6,\"b\":[[\"10.04\"]],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::BadLevel,
          "FrameRejectOneElementLevel");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":5,"
              "\"u\":6,\"b\":[[\"10.044\",\"1\"]],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::BadLevel,
          "FrameRejectTooManyPriceDigits");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":5,"
              "\"u\":6,\"b\":[[\"10.04\",\"-1\"]],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::BadLevel,
          "FrameRejectNegativeQty");
  }
  {
    BinanceDepthEvent ev;
    CHECK(parse_depth_message("not json at all", cfg, &ev) == BinanceFrameError::BadJson,
          "FrameRejectGarbage");
  }
  {
    BinanceDepthEvent ev;
    // u < U parses fine — the sequencing verdict is the sequencer's job.
    CHECK(parse_depth_message(
              "{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TESTUSDT\",\"U\":7,"
              "\"u\":6,\"b\":[],\"a\":[]}",
              cfg, &ev) == BinanceFrameError::Ok,
          "FrameUbeforeUAllowedAtParse");
  }
  {
    FeedSnapshot snap;
    std::string err;
    CHECK(parse_snapshot_body(
              "{\"lastUpdateId\":160,\"bids\":[[\"10.04\",\"0.030\"]],"
              "\"asks\":[[\"10.05\",\"1.500\"]]}",
              cfg, &snap, &err),
          "SnapshotBodyValid");
    CHECK(snap.last_update_id == 160 && snap.bids[0].qty == 30 &&
              snap.asks[0].price == 1005,
          "SnapshotBodyScaled");
    CHECK(!parse_snapshot_body("{\"bids\":[],\"asks\":[]}", cfg, &snap, &err),
          "SnapshotBodyMissingLastUpdateId");
    CHECK(!parse_snapshot_body(
              "{\"lastUpdateId\":1,\"bids\":[[\"x\",\"1\"]],\"asks\":[]}",
              cfg, &snap, &err),
          "SnapshotBodyBadLevel");
  }
}

// ------------------------------------------------------ connector session

void session_tests() {
  const BinanceConfig cfg{"TESTUSDT", 2, 3};

  Truth truth;
  truth.bids = {{1004, 10}, {1003, 20}, {1002, 15}};
  truth.asks = {{1005, 12}, {1006, 25}, {1007, 5}};
  truth.last_u = 1000;

  L2Book book;
  TruthSource rest(&truth);
  BinanceConnector::Options opt;
  opt.log_path = "/tmp/aegis_bin_unit.log";
  opt.trace_path = "/tmp/aegis_bin_unit.trace";
  opt.final_path = "/tmp/aegis_bin_unit.final";
  opt.raw_path = "/tmp/aegis_bin_unit.raw";
  BinanceConnector conn(cfg, book, &rest, opt);
  CHECK(conn.artifacts_ok(), "SessionArtifactsOpen");

  conn.on_ws_connected();
  CHECK(conn.sequencer().state() == SyncState::Syncing &&
            conn.sequencer().last_update_id() == 1000,
        "SessionStartSnapshot");

  // A: covers L+1 (U=1001 <= 1001 <= u=1002) -> apply, Synced.
  truth.bids[1004] = 30;
  truth.last_u = 1002;
  conn.on_ws_message(frame(1001, 1002, {{1004, 30}}, {}, cfg, 1002));
  CHECK(conn.sequencer().state() == SyncState::Synced &&
            conn.sequencer().counters().diffs_applied == 1,
        "SessionCoveringEventApplies");

  // B: late event, u=1000 <= L -> stale drop.
  conn.on_ws_message(frame(999, 1000, {{1004, 30}}, {}, cfg, 1000));
  CHECK(conn.sequencer().counters().stale_dropped == 1, "SessionStaleDrop");

  // C: duplicate of A -> stale drop.
  conn.on_ws_message(frame(1001, 1002, {{1004, 30}}, {}, cfg, 1002));
  CHECK(conn.sequencer().counters().stale_dropped == 2, "SessionDuplicateDrop");

  // D: continuity apply with a qty-0 ask deletion.
  truth.asks.erase(1005);
  truth.last_u = 1003;
  conn.on_ws_message(frame(1003, 1003, {}, {{1005, 0}}, cfg, 1003));
  CHECK(conn.sequencer().counters().diffs_applied == 2 &&
            !conn.sequencer().book().quantity_at(Side::Sell, 1005).has_value(),
        "SessionQtyZeroDeletes");

  // Dropped in transit (truth advances to 1005, nothing delivered).
  truth.bids[1009] = 7;
  truth.last_u = 1005;

  // E: U=1006 > L+1=1004 -> gap -> resync; the fresh snapshot (L=1006)
  // already covers E, so E goes stale — the book was re-anchored.
  truth.bids[1010] = 4;
  truth.last_u = 1006;
  conn.on_ws_message(frame(1006, 1006, {{1010, 4}}, {}, cfg, 1006));
  const SyncCounters k1 = conn.sequencer().counters();
  CHECK(k1.resyncs == 1 && k1.snapshots_applied == 2 && k1.stale_dropped == 3,
        "SessionGapResyncAnchorsAndStales");
  CHECK(conn.sequencer().book().quantity_at(Side::Buy, 1009).has_value(),
        "SessionAnchorPickedUpDroppedEvent");

  // Corrupt frame -> sentinel D(1,0) -> malformed + resync.
  conn.on_ws_message("{\"e\":\"depthUpdate\",\"E\":1,\"s\":\"TES");
  const SyncCounters k2 = conn.sequencer().counters();
  CHECK(k2.malformed == 1 && k2.resyncs == 2 && conn.frames_rejected() == 1,
        "SessionRejectedFrameSentinel");

  // F: covers the new L+1 -> apply, Synced again.
  truth.asks[1006] = 26;
  truth.last_u = 1007;
  conn.on_ws_message(frame(1007, 1007, {}, {{1006, 26}}, cfg, 1007));
  CHECK(conn.sequencer().state() == SyncState::Synced &&
            conn.sequencer().counters().diffs_applied == 3,
        "SessionRecoverAfterSentinel");

  // Disconnect + reconnect: no sequencer action (design §1.3).
  const SyncCounters before = conn.sequencer().counters();
  const SyncState s_before = conn.sequencer().state();
  conn.on_ws_disconnected();
  conn.on_ws_connected();
  CHECK(conn.sequencer().counters() == before &&
            conn.sequencer().state() == s_before,
        "SessionReconnectInert");

  // G: continuity continues across the reconnect.
  truth.bids[1003] = 21;
  truth.last_u = 1009;
  conn.on_ws_message(frame(1008, 1009, {{1003, 21}}, {}, cfg, 1009));
  CHECK(conn.sequencer().counters().diffs_applied == 4,
        "SessionContinuityAcrossReconnect");

  conn.finalize();
  conn.flush_artifacts();
  const SyncCounters k = conn.sequencer().counters();
  CHECK(k.snapshots_applied == 4 && k.diffs_applied == 4 &&
            k.stale_dropped == 3 && k.resyncs == 3 && k.malformed == 1 &&
            k.resync_exhausted == 0,
        "SessionExactCounters");
  CHECK(conn.sequencer().state() == SyncState::Syncing &&
            conn.sequencer().last_update_id() == 1009,
        "SessionFinalizeAnchors");

  // Final book exactly equals ground truth (canonical order).
  std::vector<L2Level> want_b, want_a;
  for (const auto& [p, q] : truth.bids) want_b.push_back(L2Level{p, q});
  for (const auto& [p, q] : truth.asks) want_a.push_back(L2Level{p, q});
  std::reverse(want_b.begin(), want_b.end());  // bids canonical descending
  CHECK(book.levels(Side::Buy) == want_b && book.levels(Side::Sell) == want_a,
        "SessionFinalBookExact");

  // Canonical log header sequence (interior fetches in arrival order):
  // S1 D_A D_B D_C D_D D_E S2 D_sent S3 D_F D_G S4.
  const std::vector<std::string> log = read_lines(opt.log_path);
  std::string headers;
  for (const std::string& l : log)
    if (!l.empty() && (l[0] == 'S' || l[0] == 'D'))
      headers += l[0];
  CHECK(headers == "SDDDDDSDSDDS", "SessionLogHeaderSequence");
  bool sentinel_ok = false;
  for (const std::string& l : log)
    if (l == "D\t1\t0\t0\t0") sentinel_ok = true;
  CHECK(sentinel_ok, "SessionSentinelRecordExact");
  CHECK(!log.empty() && log[0] == "S\t1000\t3\t3", "SessionFirstSnapshotRecord");

  // Trace: one V per consumed header line (10: start, 8 events, finalize).
  const std::vector<std::string> trace = read_lines(opt.trace_path);
  CHECK(trace.size() == 10, "SessionTraceLineCount");
  CHECK(!trace.empty() && trace[0].rfind("V\t1\t0\t1000\t", 0) == 0,
        "SessionTraceStartLine");

  // Final state file: exact F header + level lines.
  const std::vector<std::string> fin = read_lines(opt.final_path);
  CHECK(!fin.empty() && fin[0] == "F\t0\t1009\t4\t4\t3\t3\t1\t0",
        "SessionFinalStateHeader");
  CHECK(fin.size() == 1 + 5 + 2, "SessionFinalStateLevels");

  // Raw capture: one line per delivered frame (8 frames).
  const std::vector<std::string> raw = read_lines(opt.raw_path);
  CHECK(raw.size() == 8, "SessionRawCaptureCount");
}

}  // namespace

int main() {
  json_tests();
  message_tests();
  session_tests();
  std::printf("%d cases, %d failed\n", g_cases, g_failed);
  return g_failed == 0 ? 0 : 1;
}
