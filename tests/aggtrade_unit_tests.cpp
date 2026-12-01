// M4 T2 — aggTrade adapter unit tests: parser matrix, instrument
// numeric validation, canonical T writer/reader, sequencer basics, the
// cross-language golden fixture (byte-identical trades.log / W trace /
// Z final / raw capture) and two-run determinism.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "test_harness.hpp"

#include "aegis/trade.hpp"

using namespace aegis;

static const char* g_fixture_dir = "";

static BinanceConfig btc_cfg() { return BinanceConfig{"BTCUSDT", 8, 8}; }

// Live-verified BTCUSDT constraints (T2_PROTOCOL_NOTE.md, scale 8).
static TradeInstrument btc_inst() {
  TradeInstrument i;
  i.tick_size = 1000000;          // 0.01
  i.lot_step = 1000;              // 0.00001
  i.min_price = 1000000;          // 0.01
  i.max_price = 100000000000000;  // 1,000,000
  i.min_qty = 1000;              // 0.00001
  i.max_qty = 900000000000;      // 9000
  return i;
}

// WS frame builder: each field's raw JSON text; nullptr omits the field.
struct FrameSpec {
  const char* a = "100";
  const char* p = "\"61216.28000000\"";
  const char* q = "\"0.00302000\"";
  const char* f = "6936356893";
  const char* l = "6936356897";
  const char* t = "1796118547340";
  const char* m = "true";
  bool with_e = true;
  bool with_s = true;
  bool with_E = true;
};

static std::string mk_frame(const FrameSpec& s) {
  std::string out;
  if (s.with_e) out += "\"e\":\"aggTrade\",";
  if (s.with_E) out += "\"E\":1796118547340,";
  if (s.with_s) out += "\"s\":\"BTCUSDT\",";
  const struct { const char* key; const char* val; } fields[] = {
      {"a", s.a}, {"p", s.p}, {"q", s.q}, {"f", s.f},
      {"l", s.l}, {"T", s.t}, {"m", s.m}};
  for (const auto& fl : fields) {
    if (fl.val != nullptr)
      out += std::string("\"") + fl.key + "\":" + fl.val + ",";
  }
  out += "\"M\":true}";
  return "{" + out;
}

static std::string read_file(const std::string& path, bool* ok) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (ok != nullptr) *ok = false;
    return "";
  }
  std::stringstream ss;
  ss << f.rdbuf();
  if (ok != nullptr) *ok = true;
  return ss.str();
}

static std::vector<std::string> read_lines(const std::string& path, bool* ok) {
  std::vector<std::string> lines;
  std::ifstream f(path);
  if (!f) {
    if (ok != nullptr) *ok = false;
    return lines;
  }
  std::string ln;
  while (std::getline(f, ln)) {
    if (!ln.empty() && ln.back() == '\r') ln.pop_back();
    lines.push_back(ln);
  }
  if (ok != nullptr) *ok = true;
  return lines;
}

static void expect_files_equal(const std::string& got_path,
                                const std::string& want_path) {
  bool ok1 = false, ok2 = false;
  const std::string got = read_file(got_path, &ok1);
  const std::string want = read_file(want_path, &ok2);
  if (!ok1 || !ok2) {
    CHECK(!"cannot open artifact for compare");
    std::printf("    %s vs %s (open ok: %d/%d)\n", got_path.c_str(),
                want_path.c_str(), ok1, ok2);
    return;
  }
  if (got != want) {
    std::size_t i = 0;
    while (i < got.size() && i < want.size() && got[i] == want[i]) ++i;
    std::printf("    first difference at byte %zu (got %zu bytes, want %zu)\n",
                i, got.size(), want.size());
    std::printf("    got:  %.60s\n", got.c_str() + i);
    std::printf("    want: %.60s\n", want.c_str() + i);
  }
  CHECK(got == want);
}

// ---------------------------------------------------------------- parser

AEGIS_TEST(parse_valid_both_sides) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  CHECK(parse_aggtrade_ws_message(mk_frame(FrameSpec{}), cfg, inst, &ev) ==
        TradeFrameError::Ok);
  CHECK(ev.a == 100);
  CHECK(ev.p == 6121628000000);
  CHECK(ev.q == 302000);
  CHECK(ev.f == 6936356893);
  CHECK(ev.l == 6936356897);
  CHECK(ev.T == 1796118547340);
  CHECK(ev.E == 1796118547340);
  CHECK(ev.m);
  CHECK(ev.aggressor() == AggressorSide::Sell);  // buyer is maker
  CHECK(ev.from_ws);

  FrameSpec s;
  s.m = "false";
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::Ok);
  CHECK(!ev.m);
  CHECK(ev.aggressor() == AggressorSide::Buy);

  // Shorter venue decimals scale up to the same integer (fewer fraction
  // digits are valid; magnitude is scaled by 10^(scale - digits)).
  FrameSpec sh;
  sh.p = "\"61216.28\"";
  sh.q = "\"0.00302\"";
  CHECK(parse_aggtrade_ws_message(mk_frame(sh), cfg, inst, &ev) ==
        TradeFrameError::Ok);
  CHECK(ev.p == 6121628000000);
  CHECK(ev.q == 302000);
}

AEGIS_TEST(parse_missing_fields) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  const auto expect = [&](const FrameSpec& s, TradeFrameError want) {
    CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) == want);
  };
  FrameSpec s;
  s.a = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.p = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.q = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.f = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.l = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.t = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.m = nullptr;
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.with_E = false;  // E is REQUIRED on WS frames (verified live)
  expect(s, TradeFrameError::MissingField);
  // Wrong JSON types.
  s = FrameSpec{};
  s.a = "\"100\"";  // string, not number
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.p = "100";  // number, not string
  expect(s, TradeFrameError::MissingField);
  s = FrameSpec{};
  s.m = "1";  // number, not bool
  expect(s, TradeFrameError::MissingField);
}

AEGIS_TEST(parse_envelope_rejections) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  FrameSpec s;
  s.with_e = false;
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::NotAggTrade);
  CHECK(parse_aggtrade_ws_message("{\"e\":\"kline\"}", cfg, inst, &ev) ==
        TradeFrameError::NotAggTrade);
  s = FrameSpec{};
  s.with_s = false;
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::WrongSymbol);
  CHECK(parse_aggtrade_ws_message(
            "{\"e\":\"aggTrade\",\"E\":1,\"s\":\"ETHUSDT\",\"a\":1}",
            cfg, inst, &ev) == TradeFrameError::WrongSymbol);
  CHECK(parse_aggtrade_ws_message("not json at all", cfg, inst, &ev) ==
        TradeFrameError::BadJson);
  CHECK(parse_aggtrade_ws_message("[1,2,3]", cfg, inst, &ev) ==
        TradeFrameError::BadJson);
  // Non-integer number is outside the strict subset.
  CHECK(parse_aggtrade_ws_message(
            "{\"e\":\"aggTrade\",\"E\":1.5,\"s\":\"BTCUSDT\",\"a\":1}",
            cfg, inst, &ev) == TradeFrameError::BadJson);
  // uint64 overflow in a number → BadJson via json_parse.
  CHECK(parse_aggtrade_ws_message(
            "{\"e\":\"aggTrade\",\"E\":99999999999999999999999,"
            "\"s\":\"BTCUSDT\",\"a\":1}",
            cfg, inst, &ev) == TradeFrameError::BadJson);
}

AEGIS_TEST(parse_price_validation) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  struct Case { const char* p; TradeFrameError want; };
  const Case cases[] = {
      {"\"abc\"", TradeFrameError::BadPrice},
      {"\"\"", TradeFrameError::BadPrice},
      {"\"-\"", TradeFrameError::BadPrice},
      {"\"-61216.28000000\"", TradeFrameError::BadPrice},
      {"\"61216.2.8.0000000\"", TradeFrameError::BadPrice},
      {"\"61216.28500000\"", TradeFrameError::BadPrice},   // not a 0.01 multiple
      {"\"0.00\"", TradeFrameError::BadPrice},             // below min price
      {"\"0.01000001\"", TradeFrameError::BadPrice},      // below min price
      {"\"1000000.01000000\"", TradeFrameError::BadPrice},  // above max price
      {"\"99999999999999.99999999\"", TradeFrameError::BadPrice},  // int64 overflow
  };
  for (const Case& c : cases) {
    FrameSpec s;
    s.p = c.p;
    CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) == c.want);
  }
  // The venue price floor itself is exactly valid.
  FrameSpec s;
  s.p = "\"0.01000000\"";
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::Ok);
  CHECK(ev.p == 1000000);
}

AEGIS_TEST(parse_qty_validation) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  struct Case { const char* q; TradeFrameError want; };
  const Case cases[] = {
      {"\"xyz\"", TradeFrameError::BadQty},
      {"\"\"", TradeFrameError::BadQty},
      {"\"0.00000000\"", TradeFrameError::BadQty},      // zero quantity
      {"\"0.00000500\"", TradeFrameError::BadQty},     // 500 < min lot
      {"\"0.00001050\"", TradeFrameError::BadQty},     // not a lot multiple
      {"\"9000.00001000\"", TradeFrameError::BadQty},   // above max qty
      {"\"999999999999.99999999\"", TradeFrameError::BadQty},  // overflow
  };
  for (const Case& c : cases) {
    FrameSpec s;
    s.q = c.q;
    CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) == c.want);
  }
  // The venue min lot itself is exactly valid.
  FrameSpec s;
  s.q = "\"0.00001000\"";
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::Ok);
  CHECK(ev.q == 1000);
}

AEGIS_TEST(parse_f_gt_l_rejected) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  TradeEvent ev;
  FrameSpec s;
  s.f = "5";
  s.l = "4";
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::BadRange);
  s = FrameSpec{};  // f == l is fine (single underlying trade)
  CHECK(parse_aggtrade_ws_message(mk_frame(s), cfg, inst, &ev) ==
        TradeFrameError::Ok);
}

AEGIS_TEST(rest_body_parsing) {
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  std::vector<TradeEvent> rows;
  CHECK(parse_aggtrade_rest_body("[]", cfg, inst, &rows) ==
        TradeFrameError::Ok);
  CHECK(rows.empty());
  CHECK(parse_aggtrade_rest_body(
            "[{\"a\":102,\"p\":\"61216.29000000\",\"q\":\"0.01418000\","
            "\"f\":6936356900,\"l\":6936356942,\"T\":1796118548546,"
            "\"m\":false,\"M\":true}]",
            cfg, inst, &rows) == TradeFrameError::Ok);
  CHECK(rows.size() == 1);
  CHECK(rows[0].a == 102);
  CHECK(rows[0].p == 6121629000000);
  CHECK(rows[0].q == 1418000);
  CHECK(rows[0].E == 0);  // documented sentinel: REST rows carry no E
  CHECK(!rows[0].from_ws);
  // Not an array / bad row / all-or-nothing.
  CHECK(parse_aggtrade_rest_body("{}", cfg, inst, &rows) ==
        TradeFrameError::BadJson);
  CHECK(parse_aggtrade_rest_body("[{\"a\":1}]", cfg, inst, &rows) ==
        TradeFrameError::MissingField);
  CHECK(parse_aggtrade_rest_body(
            "[{\"a\":1,\"p\":\"0.01\",\"q\":\"0.1\",\"f\":1,\"l\":1,"
            "\"T\":1,\"m\":true},{\"a\":2}]",
            cfg, inst, &rows) == TradeFrameError::MissingField);
  CHECK(rows.empty());
}

// --------------------------------------------------------- writer / reader

AEGIS_TEST(writer_reader_roundtrip) {
  const std::string path = "/tmp/aegis_t2_roundtrip.log";
  {
    TradeLogWriter w(path);
    CHECK(w.ok());
    TradeEvent ev;
    ev.a = 100;
    ev.p = 6121628000000;
    ev.q = 302000;
    ev.f = 6936356893;
    ev.l = 6936356897;
    ev.T = 1796118547340;
    ev.E = 0;
    ev.m = true;
    w.trade(ev);
    ev.a = 101;
    ev.E = 1796118548383;
    ev.m = false;
    w.trade(ev);
    w.flush();
  }
  std::vector<TradeEvent> back;
  std::string err;
  CHECK(read_trades_log(path, &back, &err));
  CHECK(back.size() == 2);
  if (back.size() == 2) {
    CHECK(back[0].a == 100 && back[0].p == 6121628000000 &&
          back[0].q == 302000 && back[0].f == 6936356893 &&
          back[0].l == 6936356897 && back[0].T == 1796118547340 &&
          back[0].E == 0 && back[0].m);
    CHECK(back[1].a == 101 && back[1].E == 1796118548383 && !back[1].m);
  }
}

AEGIS_TEST(reader_rejects_malformed) {
  struct Case { std::string content; const char* why; };
  const Case cases[] = {
      {"X\t100\t1\t1\t1\t1\t1\t1\t1\n", "wrong tag"},
      {"T\t100\t1\t1\t1\t1\t1\t1\n", "8 fields"},
      {"T\t100\t1\t1\t1\t1\t1\t1\t1\t1\n", "10 fields"},
      {"T\taaa\t1\t1\t1\t1\t1\t1\t1\n", "non-numeric a"},
      {"T\t0100\t1\t1\t1\t1\t1\t1\t1\n", "leading zero"},
      {"T\t100\t-5\t1\t1\t1\t1\t1\t1\n", "negative p"},
      {"T\t100\t1\t1\t5\t4\t1\t1\t1\n", "f > l"},
      {"T\t100\t1\t1\t1\t1\t1\t1\t2\n", "m must be 0/1"},
      {"T\t100\t1\t1\t1\t1\t1\t1\tx\n", "m non-numeric"},
      {"T\t99999999999999999999\t1\t1\t1\t1\t1\t1\t1\n", "u64 overflow"},
      {"T\t100\t1\t1\t1\t1\t1\t1\t1", "missing trailing newline"},
  };
  for (const Case& c : cases) {
    const std::string path = "/tmp/aegis_t2_reader_bad.log";
    { std::ofstream(path, std::ios::binary) << c.content; }
    std::vector<TradeEvent> back;
    std::string err;
    const bool ok = read_trades_log(path, &back, &err);
    if (ok)
      std::printf("    reader accepted (%s): %s\n", c.why, c.content.c_str());
    CHECK(!ok);
    CHECK(!err.empty());
  }
  // Empty file is a valid empty log.
  {
    const std::string path = "/tmp/aegis_t2_reader_empty.log";
    { std::ofstream(path, std::ios::binary); }
    std::vector<TradeEvent> back;
    std::string err;
    CHECK(read_trades_log(path, &back, &err));
    CHECK(back.empty());
  }
}

// ------------------------------------------------------------ sequencer

namespace {

class NullSink final : public TradeSink {
 public:
  void on_accepted(const TradeEvent&) override {}
};

class FailSource final : public TradeGapSource {
 public:
  bool fetch_from(std::uint64_t, std::uint32_t,
                  std::vector<TradeEvent>*) override {
    return false;
  }
};

std::vector<TradeEvent> make_run(std::uint64_t a0, std::size_t n) {
  std::vector<TradeEvent> evs;
  for (std::size_t i = 0; i < n; ++i) {
    TradeEvent ev;
    ev.a = a0 + i;
    ev.p = 6121628000000;
    ev.q = 1000;
    ev.f = 1;
    ev.l = 1;
    ev.T = 1796118547340;
    ev.E = 1796118547340;
    ev.m = (i % 2) == 0;
    evs.push_back(ev);
  }
  return evs;
}

}  // namespace

AEGIS_TEST(sequencer_anchor_and_contiguous) {
  NullSink sink;
  FailSource src;
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  CHECK(seq.state() == TradeSeqState::Init);
  // The anchor is ANY id — no assumption about the venue's current id.
  const std::vector<TradeEvent> run = make_run(4138190863, 5);
  for (const TradeEvent& ev : run) seq.on_trade(ev);
  CHECK(seq.state() == TradeSeqState::Live);
  CHECK(seq.first_a() == 4138190863);
  CHECK(seq.last_a() == 4138190867);
  CHECK(seq.next_a() == 4138190868);
  CHECK(seq.counters().ws_accepted == 5);
  // Duplicate below the high-water mark: counted, no second accept.
  seq.on_trade(run[2]);
  CHECK(seq.counters().duplicates == 1);
  CHECK(seq.counters().ws_accepted == 5);
  CHECK(seq.last_a() == 4138190867);
}

// ------------------------------------------------- golden fixture replay

namespace {

// Serves the scripted fixture pages and records them through the adapter
// (the same call order the live gap source uses).
class FixtureGapSource final : public TradeGapSource {
 public:
  FixtureGapSource(const BinanceConfig& cfg, const TradeInstrument& inst,
                   std::vector<std::string> pages)
      : cfg_(cfg), inst_(inst), pages_(std::move(pages)) {}

  void set_adapter(TradeAdapter* a) { adapter_ = a; }

  bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                  std::vector<TradeEvent>* out) override {
    ++fetches_;
    if (pos_ >= pages_.size()) return false;
    const std::string body = pages_[pos_++];
    if (adapter_ != nullptr) adapter_->note_backfill_page(from_id, limit, body);
    return parse_aggtrade_rest_body(body, cfg_, inst_, out) ==
           TradeFrameError::Ok;
  }

  std::uint32_t fetches() const { return fetches_; }

 private:
  BinanceConfig cfg_;
  TradeInstrument inst_;
  TradeAdapter* adapter_ = nullptr;
  std::vector<std::string> pages_;
  std::size_t pos_ = 0;
  std::uint32_t fetches_ = 0;
};

static std::string strip_eol(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

// Replays tests/fixtures/aggtrade through a full adapter into out_dir.
// Returns "" on success, else a description of the setup failure.
static std::string run_golden(const std::string& out_dir) {
  const std::string fx = g_fixture_dir;
  if (fx[0] == '\0') return "fixture dir not set";
  const int rmrc [[maybe_unused]] =
      std::system(("rm -rf " + out_dir + " && mkdir -p " + out_dir).c_str());

  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();

  bool ok = false;
  const std::string page = read_file(fx + "/page_102.json", &ok);
  if (!ok) return "cannot read page fixture";
  std::vector<std::string> pages;
  pages.push_back(strip_eol(page));

  const std::vector<std::string> frames = read_lines(fx + "/frames.jsonl", &ok);
  if (!ok) return "cannot read frames fixture";

  FixtureGapSource src(cfg, inst, std::move(pages));
  TradeAdapter::Options opt;
  opt.log_path = out_dir + "/trades.log";
  opt.trace_path = out_dir + "/trade.trace";
  opt.final_path = out_dir + "/trade.final";
  opt.raw_path = out_dir + "/raw_capture.log";
  opt.sidecar_path = "";  // diagnostics off: canonical bytes only
  TradeAdapter adapter(cfg, inst, &src, opt);
  src.set_adapter(&adapter);

  adapter.on_ws_connected();
  for (const std::string& f : frames) adapter.on_ws_message(f);
  adapter.on_ws_disconnected();
  adapter.finalize();
  return "";
}

}  // namespace

AEGIS_TEST(golden_fixture_byte_identical) {
  const std::string out = "/tmp/aegis_t2_golden_run1";
  const std::string err = run_golden(out);
  CHECK(err.empty());
  if (!err.empty()) {
    std::printf("    setup: %s\n", err.c_str());
    return;
  }
  const std::string fx = g_fixture_dir;
  expect_files_equal(out + "/trades.log", fx + "/trades.log");
  expect_files_equal(out + "/trade.trace", fx + "/trade.trace");
  expect_files_equal(out + "/trade.final", fx + "/trade.final");
  expect_files_equal(out + "/raw_capture.log", fx + "/frames_capture.log");
}

AEGIS_TEST(adapter_determinism_two_runs) {
  // Identical exchange-event input (frames + backfill pages) must yield
  // byte-identical canonical artifacts — receive times are externalized
  // to the (disabled) sidecar, so nothing wall-clock leaks into bytes.
  const std::string e1 = run_golden("/tmp/aegis_t2_golden_run1");
  const std::string e2 = run_golden("/tmp/aegis_t2_golden_run2");
  CHECK(e1.empty());
  CHECK(e2.empty());
  if (!e1.empty() || !e2.empty()) return;
  expect_files_equal("/tmp/aegis_t2_golden_run1/trades.log",
                     "/tmp/aegis_t2_golden_run2/trades.log");
  expect_files_equal("/tmp/aegis_t2_golden_run1/trade.trace",
                     "/tmp/aegis_t2_golden_run2/trade.trace");
  expect_files_equal("/tmp/aegis_t2_golden_run1/trade.final",
                     "/tmp/aegis_t2_golden_run2/trade.final");
  expect_files_equal("/tmp/aegis_t2_golden_run1/raw_capture.log",
                     "/tmp/aegis_t2_golden_run2/raw_capture.log");
}

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr,
                 "usage: aegis_aggtrade_unit_tests <fixtures/aggtrade dir>\n");
    return 2;
  }
  g_fixture_dir = argv[1];
  return aegis::test::run_all();
}
