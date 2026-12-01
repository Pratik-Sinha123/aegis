// M4 T2 — gap-recovery and sequencing scenarios: bounded backfill,
// pagination, overshoot, overlap, fail-closed discontinuities, fetch
// failures, recovery budget, reconnect replay, reject self-heal,
// multi-symbol isolation, and a 100k-event stress run with exactly
// recorded counters and two-run byte determinism.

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

namespace {

BinanceConfig btc_cfg() { return BinanceConfig{"BTCUSDT", 8, 8}; }

TradeInstrument btc_inst() {
  TradeInstrument i;
  i.tick_size = 1000000;
  i.lot_step = 1000;
  i.min_price = 1000000;
  i.max_price = 100000000000000;
  i.min_qty = 1000;
  i.max_qty = 900000000000;
  return i;
}

TradeInstrument eth_inst() {
  TradeInstrument i;
  i.tick_size = 1000000;
  i.lot_step = 10000;   // ETHUSDT step 0.0001 (verified live)
  i.min_price = 1000000;
  i.max_price = 100000000000000;
  i.min_qty = 10000;
  i.max_qty = 900000000000;
  return i;
}

class NullSink final : public TradeSink {
 public:
  void on_accepted(const TradeEvent&) override {}
};

// Serves pre-built JSON page bodies in order (adapter-level scenarios).
class ScriptedPages final : public TradeGapSource {
 public:
  ScriptedPages(const BinanceConfig& cfg, const TradeInstrument& inst,
                std::vector<std::string> bodies)
      : cfg_(cfg), inst_(inst), bodies_(std::move(bodies)) {}

  void set_adapter(TradeAdapter* a) { adapter_ = a; }

  bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                  std::vector<TradeEvent>* out) override {
    ++fetches_;
    if (pos_ >= bodies_.size()) return false;  // exhausted → fetch failure
    const std::string body = bodies_[pos_++];
    if (adapter_ != nullptr) adapter_->note_backfill_page(from_id, limit, body);
    return parse_aggtrade_rest_body(body, cfg_, inst_, out) ==
           TradeFrameError::Ok;
  }

  std::uint32_t fetches() const { return fetches_; }

 private:
  BinanceConfig cfg_;
  TradeInstrument inst_;
  TradeAdapter* adapter_ = nullptr;
  std::vector<std::string> bodies_;
  std::size_t pos_ = 0;
  std::uint32_t fetches_ = 0;
};

// Model-based source: deterministic rows [from, min(from+limit, last)].
class ModelSource final : public TradeGapSource {
 public:
  ModelSource(std::uint64_t last_id) : last_(last_id) {}

  bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                  std::vector<TradeEvent>* out) override {
    ++fetches_;
    out->clear();
    for (std::uint64_t a = from_id;
         a < from_id + limit && a <= last_; ++a) {
      TradeEvent ev;
      ev.a = a;
      ev.p = 6121628000000 + static_cast<PriceTicks>(a % 100) * 1000000;
      ev.q = 1000 + static_cast<QuantityLots>(a % 7) * 1000;
      ev.f = a;
      ev.l = a + 3;
      ev.T = 1796118547340 + a;
      ev.E = 0;
      ev.m = (a % 2) == 0;
      ev.from_ws = false;
      out->push_back(ev);
    }
    return true;
  }

  std::uint32_t fetches() const { return fetches_; }

 private:
  std::uint64_t last_;
  std::uint32_t fetches_ = 0;
};

// Serves hand-built event pages in order (sequencer-level scenarios).
class RowsSource final : public TradeGapSource {
 public:
  explicit RowsSource(std::vector<std::vector<TradeEvent>> pages)
      : pages_(std::move(pages)) {}

  bool fetch_from(std::uint64_t from_id, std::uint32_t,
                  std::vector<TradeEvent>* out) override {
    ++fetches_;
    from_ids_.push_back(from_id);
    if (pos_ >= pages_.size()) return false;
    *out = pages_[pos_++];
    return true;
  }

  std::uint32_t fetches() const { return fetches_; }
  const std::vector<std::uint64_t>& from_ids() const { return from_ids_; }

 private:
  std::vector<std::vector<TradeEvent>> pages_;
  std::size_t pos_ = 0;
  std::uint32_t fetches_ = 0;
  std::vector<std::uint64_t> from_ids_;
};

std::vector<TradeEvent> rows(std::uint64_t lo, std::uint64_t hi,
                             bool from_ws = false) {
  std::vector<TradeEvent> out;
  for (std::uint64_t a = lo; a <= hi; ++a) {
    TradeEvent ev;
    ev.a = a;
    ev.p = 6121628000000;
    ev.q = 1000;
    ev.f = a;
    ev.l = a + 2;
    ev.T = 1796118547340 + a;
    ev.E = from_ws ? 1796118547340 + a : 0;
    ev.m = (a % 2) == 0;
    ev.from_ws = from_ws;
    out.push_back(ev);
  }
  return out;
}

TradeEvent mk_ev(std::uint64_t a) { return rows(a, a, true)[0]; }

std::string read_file(const std::string& path, bool* ok) {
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

void expect_files_equal(const std::string& a, const std::string& b) {
  bool ok1 = false, ok2 = false;
  const std::string x = read_file(a, &ok1);
  const std::string y = read_file(b, &ok2);
  if (!ok1 || !ok2) {
    CHECK(!"cannot open artifact");
    return;
  }
  if (x != y) {
    std::size_t i = 0;
    while (i < x.size() && i < y.size() && x[i] == y[i]) ++i;
    std::printf("    first difference at byte %zu (%zu vs %zu bytes)\n", i,
                x.size(), y.size());
  }
  CHECK(x == y);
}

std::string ws_frame(const std::string& symbol, std::uint64_t a) {
  std::ostringstream o;
  o << "{\"e\":\"aggTrade\",\"E\":" << (1796118547341 + a)
    << ",\"s\":\"" << symbol << "\",\"a\":" << a
    << ",\"p\":\"61216.28000000\",\"q\":\"0.00302000\""
    << ",\"f\":" << a << ",\"l\":" << (a + 2)
    << ",\"T\":" << (1796118547340 + a)
    << ",\"m\":" << ((a % 2) == 0 ? "true" : "false") << ",\"M\":true}";
  return o.str();
}

std::string rest_page(const std::vector<std::uint64_t>& ids) {
  std::ostringstream o;
  o << '[';
  for (std::size_t i = 0; i < ids.size(); ++i) {
    if (i != 0) o << ',';
    const std::uint64_t a = ids[i];
    o << "{\"a\":" << a
      << ",\"p\":\"61216.28000000\",\"q\":\"0.00302000\""
      << ",\"f\":" << a << ",\"l\":" << (a + 2)
      << ",\"T\":" << (1796118547340 + a)
      << ",\"m\":" << ((a % 2) == 0 ? "true" : "false") << ",\"M\":true}";
  }
  o << ']';
  return o.str();
}

struct DirMaker {
  explicit DirMaker(const std::string& name) {
    dir = "/tmp/" + name;
    const int rmrc [[maybe_unused]] =
        std::system(("rm -rf " + dir + " && mkdir -p " + dir).c_str());
  }
  std::string dir;
};

// Expected canonical T record line (mirrors the writer's format exactly;
// values derived independently from the frame builder's formulas).
std::string t_line(std::uint64_t a, bool rest_sourced) {
  std::ostringstream o;
  o << "T\t" << a << "\t6121628000000\t302000\t" << a << '\t' << (a + 2)
    << '\t' << (1796118547340 + a) << '\t'
    << (rest_sourced ? 0 : 1796118547341 + a) << '\t'
    << ((a % 2) == 0 ? 1 : 0) << '\n';
  return o.str();
}

// Parsed Z (final) line: state + first/last/next + 13 counters.
struct ZLine {
  int state = 0;
  std::uint64_t first = 0, last = 0, next = 0;
  std::uint64_t c[13] = {};
};

bool parse_z_line(const std::string& path, ZLine* z) {
  bool ok = false;
  const std::string text = read_file(path, &ok);
  if (!ok) return false;
  std::vector<std::string> fl;
  std::size_t pos = 0;
  while (true) {
    const std::size_t tab = text.find('\t', pos);
    if (tab == std::string::npos) {
      std::string last = text.substr(pos);
      while (!last.empty() && (last.back() == '\n' || last.back() == '\r'))
        last.pop_back();
      fl.push_back(last);
      break;
    }
    fl.push_back(text.substr(pos, tab - pos));
    pos = tab + 1;
  }
  if (fl.size() != 18 || fl[0] != "Z") return false;
  z->state = static_cast<int>(std::strtoull(fl[1].c_str(), nullptr, 10));
  z->first = std::strtoull(fl[2].c_str(), nullptr, 10);
  z->last = std::strtoull(fl[3].c_str(), nullptr, 10);
  z->next = std::strtoull(fl[4].c_str(), nullptr, 10);
  for (int i = 0; i < 13; ++i)
    z->c[i] = std::strtoull(fl[5 + i].c_str(), nullptr, 10);
  return true;
}

}  // namespace

// --------------------------------------------------- fail-closed matrix

AEGIS_TEST(fetch_failure_invalidates) {
  NullSink sink;
  RowsSource src({});  // every fetch fails
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(3));  // gap [2] → fetch fails → Invalid
  CHECK(seq.state() == TradeSeqState::Invalid);
  CHECK(seq.counters().fetch_failures == 1);
  CHECK(seq.counters().ws_accepted == 1);
  CHECK(seq.counters().gaps_opened == 1);
  seq.on_trade(mk_ev(4));  // dropped while Invalid
  CHECK(seq.counters().invalid_dropped == 1);
  CHECK(seq.counters().ws_accepted == 1);
  CHECK(seq.last_a() == 1);
}

AEGIS_TEST(empty_page_discontinuity) {
  NullSink sink;
  RowsSource src({{}});  // one empty page
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(3));
  CHECK(seq.state() == TradeSeqState::Invalid);
  CHECK(seq.counters().discontinuities == 1);
  CHECK(seq.counters().rest_accepted == 0);
}

AEGIS_TEST(hole_at_next_invalidates) {
  NullSink sink;
  RowsSource src({rows(7, 8)});  // first id 7 > next 2
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(5));
  CHECK(seq.state() == TradeSeqState::Invalid);
  CHECK(seq.counters().discontinuities == 1);
  CHECK(seq.counters().rest_accepted == 0);
}

AEGIS_TEST(hole_inside_page_invalidates) {
  NullSink sink;
  RowsSource src({rows(2, 3) /* then hole */ });
  // Page [2,3,5]: after 2,3 the page jumps to 5 — venue skipped [4].
  std::vector<TradeEvent> page = rows(2, 3);
  page.push_back(rows(5, 5)[0]);
  RowsSource src2({page});
  TradeSequencer seq(&sink, &src2, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(6));  // gap [2..5]
  CHECK(seq.state() == TradeSeqState::Invalid);
  CHECK(seq.counters().discontinuities == 1);
  CHECK(seq.counters().rest_accepted == 2);  // 2 and 3 accepted before hole
  (void)src;
}

AEGIS_TEST(recovery_budget_exhausted) {
  NullSink sink;
  RowsSource src({rows(2, 10)});  // 9 rows fill only part of the gap
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 1});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(20));  // gap [2..19], budget 1 page
  CHECK(seq.state() == TradeSeqState::Invalid);
  CHECK(seq.counters().recovery_bounds == 1);
  CHECK(seq.counters().rest_accepted == 9);
  CHECK(seq.counters().gap_pages == 1);
}

// ------------------------------------------------------ happy recovery

AEGIS_TEST(gap_fill_with_overshoot) {
  NullSink sink;
  // Page [3,4,5,6,7]; trigger 5; rows >= 5 dropped as overshoot.
  RowsSource src({rows(3, 7)});
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(2));
  seq.on_trade(mk_ev(5));  // gap [3,4]
  CHECK(seq.state() == TradeSeqState::Live);
  CHECK(seq.first_a() == 1);
  CHECK(seq.last_a() == 5);
  CHECK(seq.next_a() == 6);
  CHECK(seq.counters().ws_accepted == 3);   // 1, 2, 5
  CHECK(seq.counters().rest_accepted == 2);  // 3, 4
  CHECK(seq.counters().gaps_opened == 1);
  CHECK(seq.counters().gap_pages == 1);
  CHECK(seq.counters().overshoot_dropped == 3);  // page rows 5,6,7
  CHECK(seq.counters().rest_rows == 5);
  // WS now delivers 6 (dropped from the page earlier) — accepted once.
  seq.on_trade(mk_ev(6));
  CHECK(seq.counters().ws_accepted == 4);
  CHECK(seq.counters().duplicates == 0);
  CHECK(seq.last_a() == 6);
}

AEGIS_TEST(page_overlap_dedup) {
  NullSink sink;
  // Page [1,2,3,4]: 1 already accepted (duplicate), 2,3 filled, 4 is
  // the trigger (overshoot, delivered by WS right after).
  RowsSource src({rows(1, 4)});
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(4));  // gap [2,3]
  CHECK(seq.state() == TradeSeqState::Live);
  CHECK(seq.counters().duplicates == 1);    // page row 1
  CHECK(seq.counters().overshoot_dropped == 1);  // page row 4
  CHECK(seq.counters().rest_accepted == 2);      // 2, 3
  CHECK(seq.counters().ws_accepted == 2);         // 1, 4 (trigger)
  CHECK(seq.last_a() == 4);
  CHECK(seq.next_a() == 5);
}

AEGIS_TEST(multi_page_backfill) {
  NullSink sink;
  // Gap [2..10] with page_limit 4 → three pages: [2..5], [6..9], [10].
  RowsSource src({rows(2, 5), rows(6, 9), rows(10, 10)});
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{4, 8});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(11));
  CHECK(seq.state() == TradeSeqState::Live);
  CHECK(seq.counters().gap_pages == 3);
  CHECK(seq.counters().rest_accepted == 9);
  CHECK(seq.counters().ws_accepted == 2);  // 1 and the trigger 11
  CHECK(seq.last_a() == 11);
  CHECK(seq.next_a() == 12);
  // The sequencer always asks from next, never from a guessed id.
  const std::vector<std::uint64_t> want_from = {2, 6, 10};
  CHECK(src.from_ids() == want_from);
}

AEGIS_TEST(ws_redelivery_after_backfill_is_duplicate) {
  NullSink sink;
  RowsSource src({rows(2, 3)});
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  seq.on_trade(mk_ev(1));
  seq.on_trade(mk_ev(4));  // 2,3 REST-filled; trigger 4
  CHECK(seq.counters().rest_accepted == 2);
  // The venue redelivers 2 over the socket AFTER the backfill logged it.
  seq.on_trade(mk_ev(2));
  CHECK(seq.counters().duplicates == 1);
  CHECK(seq.counters().ws_accepted == 2);
  CHECK(seq.last_a() == 4);
}

AEGIS_TEST(reconnect_replay_duplicates) {
  NullSink sink;
  RowsSource src({});  // never fetched: no gaps
  TradeSequencer seq(&sink, &src, TradeSequencer::Options{64, 4});
  for (const TradeEvent& ev : rows(1, 100, true)) seq.on_trade(ev);
  // A reconnect replays an old window: all below water, all duplicates.
  for (const TradeEvent& ev : rows(50, 60, true)) seq.on_trade(ev);
  CHECK(seq.counters().duplicates == 11);
  CHECK(seq.counters().ws_accepted == 100);
  // Then live delivery continues in order.
  seq.on_trade(mk_ev(101));
  CHECK(seq.state() == TradeSeqState::Live);
  CHECK(seq.counters().ws_accepted == 101);
  CHECK(seq.next_a() == 102);
}

// ------------------------------------------------- adapter-level scenarios

AEGIS_TEST(reject_self_heals_through_backfill) {
  DirMaker d("aegis_t2_rec_selfheal");
  const BinanceConfig cfg = btc_cfg();
  const TradeInstrument inst = btc_inst();
  ScriptedPages src(cfg, inst, {rest_page({3})});
  TradeAdapter::Options opt;
  opt.log_path = d.dir + "/trades.log";
  opt.trace_path = d.dir + "/trade.trace";
  opt.final_path = d.dir + "/trade.final";
  opt.raw_path = d.dir + "/raw_capture.log";
  opt.sidecar_path = "";
  TradeAdapter adapter(cfg, inst, &src, opt);
  src.set_adapter(&adapter);

  adapter.on_ws_message(ws_frame("BTCUSDT", 1));
  adapter.on_ws_message(ws_frame("BTCUSDT", 2));
  adapter.on_ws_message("{not json");  // rejected: id 3 unknown
  adapter.on_ws_message(ws_frame("BTCUSDT", 4));  // gap detected → backfill
  adapter.finalize();

  CHECK(adapter.frames_rejected() == 1);
  CHECK(adapter.sequencer().state() == TradeSeqState::Live);
  CHECK(adapter.sequencer().counters().gaps_opened == 1);
  CHECK(adapter.sequencer().counters().rest_accepted == 1);

  std::string expected;
  expected += t_line(1, false);
  expected += t_line(2, false);
  expected += t_line(3, true);   // REST-sourced: E = 0 sentinel
  expected += t_line(4, false);
  bool ok = false;
  const std::string got = read_file(d.dir + "/trades.log", &ok);
  CHECK(ok);
  if (ok && got != expected) {
    std::printf("    expected:\n%s    got:\n%s", expected.c_str(),
                got.c_str());
  }
  CHECK(got == expected);

  ZLine z;
  CHECK(parse_z_line(d.dir + "/trade.final", &z));
  CHECK(z.state == 1);          // Live
  CHECK(z.first == 1);
  CHECK(z.last == 4);
  CHECK(z.next == 5);
  CHECK(z.c[0] == 3);   // ws_events (1,2,4 — the reject is not fed)
  CHECK(z.c[1] == 1);   // rest_rows
  CHECK(z.c[2] == 3);   // ws_accepted
  CHECK(z.c[3] == 1);   // rest_accepted
  CHECK(z.c[4] == 0);   // duplicates
  CHECK(z.c[5] == 1);   // gaps_opened
  CHECK(z.c[6] == 1);   // gap_pages
  CHECK(z.c[9] == 0);   // discontinuities
  CHECK(z.c[10] == 0);  // fetch_failures
  CHECK(z.c[12] == 1);  // rejects (last field)
}

AEGIS_TEST(multi_symbol_isolation) {
  DirMaker db("aegis_t2_rec_btc");
  DirMaker de("aegis_t2_rec_eth");
  const BinanceConfig btc = btc_cfg();
  const BinanceConfig eth{"ETHUSDT", 8, 8};

  ScriptedPages btc_src(btc, btc_inst(), {});
  ScriptedPages eth_src(eth, eth_inst(), {});
  TradeAdapter::Options bopt;
  bopt.log_path = db.dir + "/trades.log";
  bopt.trace_path = db.dir + "/trade.trace";
  bopt.final_path = db.dir + "/trade.final";
  bopt.sidecar_path = "";
  TradeAdapter btc_adapter(btc, btc_inst(), &btc_src, bopt);
  btc_src.set_adapter(&btc_adapter);

  TradeAdapter::Options eopt;
  eopt.log_path = de.dir + "/trades.log";
  eopt.trace_path = de.dir + "/trade.trace";
  eopt.final_path = de.dir + "/trade.final";
  eopt.sidecar_path = "";
  TradeAdapter eth_adapter(eth, eth_inst(), &eth_src, eopt);
  eth_src.set_adapter(&eth_adapter);

  std::ostringstream eth_q;
  eth_q << "{\"e\":\"aggTrade\",\"E\":1796118547341,\"s\":\"ETHUSDT\","
         << "\"a\":1,\"p\":\"3000.12000000\",\"q\":\"0.00030000\","
         << "\"f\":10,\"l\":12,\"T\":1796118547340,\"m\":false,"
         << "\"M\":true}";
  const std::string eth_frame = eth_q.str();

  // Interleaved delivery: each adapter sequences its own symbol only.
  for (int i = 1; i <= 3; ++i) {
    btc_adapter.on_ws_message(ws_frame("BTCUSDT", i));
    std::string f = eth_frame;
    // patch the id in place (ids 1..3): replace "a":1 textually
    const std::string from = "\"a\":1,";
    const std::string to = "\"a\":" + std::to_string(i) + ",";
    const std::size_t at = f.find(from);
    CHECK(at != std::string::npos);
    f.replace(at, from.size(), to);
    eth_adapter.on_ws_message(f);
  }
  CHECK(btc_adapter.sequencer().counters().ws_accepted == 3);
  CHECK(eth_adapter.sequencer().counters().ws_accepted == 3);
  CHECK(btc_adapter.sequencer().last_a() == 3);
  CHECK(eth_adapter.sequencer().last_a() == 3);

  // Wrong symbol: the BTC frame is rejected by the ETH adapter.
  eth_adapter.on_ws_message(ws_frame("BTCUSDT", 4));
  CHECK(eth_adapter.frames_rejected() == 1);
  CHECK(eth_adapter.sequencer().next_a() == 4);

  // Instrument isolation: q = 0.00015 (15000 lots) is a valid BTC lot
  // multiple (1000) but NOT an ETHUSDT lot multiple (10000).
  std::string btc_only = ws_frame("BTCUSDT", 4);
  const std::size_t q_at = btc_only.find("0.00302000");
  CHECK(q_at != std::string::npos);
  btc_only.replace(q_at, 10, "0.00015000");
  std::string eth_same = ws_frame("ETHUSDT", 4);
  eth_same.replace(eth_same.find("0.00302000"), 10, "0.00015000");
  const std::size_t px = eth_same.find("61216.28000000");
  eth_same.replace(px, 14, "3000.12000000");

  btc_adapter.on_ws_message(btc_only);
  eth_adapter.on_ws_message(eth_same);
  CHECK(btc_adapter.sequencer().counters().ws_accepted == 4);
  CHECK(btc_adapter.frames_rejected() == 0);
  CHECK(eth_adapter.frames_rejected() == 2);  // WrongSymbol + BadQty
  CHECK(eth_adapter.sequencer().next_a() == 4);
}

// --------------------------------------------------------------- stress

// 100,000 aggregate ids, 50 gaps of 9 ids each (450 REST-filled), pages of
// 500 rows (490–491 overshoot rows per page, dropped and later delivered
// by the WS feed). All counts below are recorded expectations, computed
// independently of the implementation.
AEGIS_TEST(stress_100k_recorded_counts_and_determinism) {
  const std::string n1 = "aegis_t2_stress1";
  const std::string n2 = "aegis_t2_stress2";
  {
    DirMaker d(n1);
    const BinanceConfig cfg = btc_cfg();
    const TradeInstrument inst = btc_inst();
    ModelSource src(100000);
    TradeAdapter::Options opt;
    opt.log_path = d.dir + "/trades.log";
    opt.trace_path = d.dir + "/trade.trace";
    opt.final_path = d.dir + "/trade.final";
    opt.raw_path = d.dir + "/raw_capture.log";
    opt.sidecar_path = "";
    opt.backfill_page_limit = 500;
    opt.max_backfill_pages = 200;
    TradeAdapter adapter(cfg, inst, &src, opt);

    for (int g = 0; g < 50; ++g) {
      const std::uint64_t start = static_cast<std::uint64_t>(g) * 2000;
      for (std::uint64_t a = start + 1; a <= start + 1990; ++a)
        adapter.on_ws_message(ws_frame("BTCUSDT", a));
      adapter.on_ws_message(ws_frame("BTCUSDT", start + 2000));  // gap [start+1991, start+1999]
    }
    adapter.finalize();

    CHECK(adapter.sequencer().state() == TradeSeqState::Live);
    CHECK(adapter.frames_rejected() == 0);

    std::vector<TradeEvent> back;
    std::string err;
    CHECK(read_trades_log(d.dir + "/trades.log", &back, &err));
    CHECK(back.size() == 100000);
    if (back.size() == 100000) {
      CHECK(back[0].a == 1);
      CHECK(back[99999].a == 100000);
      bool contiguous = true;
      for (std::size_t i = 1; i < back.size(); ++i)
        if (back[i].a != back[i - 1].a + 1) contiguous = false;
      CHECK(contiguous);  // every id in [1, 100000] accepted exactly once
    }

    ZLine z;
    CHECK(parse_z_line(d.dir + "/trade.final", &z));
    CHECK(z.state == 1);
    CHECK(z.first == 1);
    CHECK(z.last == 100000);
    CHECK(z.next == 100001);
    CHECK(z.c[0] == 99550);  // ws_events = 100000 - 450
    CHECK(z.c[1] == 24510);  // rest_rows = 49 pages x 500 + 1 x 10
    CHECK(z.c[2] == 99550);  // ws_accepted
    CHECK(z.c[3] == 450);    // rest_accepted = 50 gaps x 9
    CHECK(z.c[4] == 0);      // duplicates
    CHECK(z.c[5] == 50);     // gaps_opened
    CHECK(z.c[6] == 50);     // gap_pages
    CHECK(z.c[7] == 24060);  // overshoot = 49 x 491 + 1 (last page ends at 100000)
    CHECK(z.c[8] == 0);      // discontinuities
    CHECK(z.c[9] == 0);      // fetch_failures
    CHECK(z.c[10] == 0);     // recovery_bounds
    CHECK(z.c[11] == 0);    // invalid_dropped
    CHECK(z.c[12] == 0);    // rejects
  }
  {
    // Identical feed, second run → byte-identical canonical artifacts.
    DirMaker d(n2);
    const BinanceConfig cfg = btc_cfg();
    const TradeInstrument inst = btc_inst();
    ModelSource src(100000);
    TradeAdapter::Options opt;
    opt.log_path = d.dir + "/trades.log";
    opt.trace_path = d.dir + "/trade.trace";
    opt.final_path = d.dir + "/trade.final";
    opt.raw_path = d.dir + "/raw_capture.log";
    opt.sidecar_path = "";
    opt.backfill_page_limit = 500;
    opt.max_backfill_pages = 200;
    TradeAdapter adapter(cfg, inst, &src, opt);
    for (int g = 0; g < 50; ++g) {
      const std::uint64_t start = static_cast<std::uint64_t>(g) * 2000;
      for (std::uint64_t a = start + 1; a <= start + 1990; ++a)
        adapter.on_ws_message(ws_frame("BTCUSDT", a));
      adapter.on_ws_message(ws_frame("BTCUSDT", start + 2000));
    }
    adapter.finalize();
  }
  expect_files_equal("/tmp/" + n1 + "/trades.log", "/tmp/" + n2 + "/trades.log");
  expect_files_equal("/tmp/" + n1 + "/trade.trace", "/tmp/" + n2 + "/trade.trace");
  expect_files_equal("/tmp/" + n1 + "/trade.final", "/tmp/" + n2 + "/trade.final");
  expect_files_equal("/tmp/" + n1 + "/raw_capture.log",
                     "/tmp/" + n2 + "/raw_capture.log");
}

int main() { return aegis::test::run_all(); }
