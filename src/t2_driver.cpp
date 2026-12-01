// M4 T2 — the live aggTrade driver, modeled on the G4 driver discipline.
// Owns the shell threads, wires WsShell → TradeAdapter (the frozen
// translate-and-log T-namespace surface), RestShell-style REST →
// LiveTradeGapSource for bounded backfill, enforces the run clock and
// signals, flushes artifacts and writes the run manifest. The driver
// NEVER sequences or parses venue frames itself — the adapter owns that.
// Like aegis_g4_driver this is NOT a ctest: it touches the public
// Internet on purpose.
//
// Usage: aegis_t2_driver [--symbol BTCUSDT] [--out DIR] [--seconds N]
//                       [--ws-host H] [--ws-port P] [--rest-host H]

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "aegis/backoff.hpp"
#include "aegis/rest_shell.hpp"
#include "aegis/trade.hpp"
#include "aegis/ws_shell.hpp"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop.store(true); }

std::string utc_stamp() {
  const std::time_t now = std::time(nullptr);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y%m%dT%H%M%SZ", std::gmtime(&now));
  return buf;
}

void mkdirs(const std::filesystem::path& p) {
  std::error_code ec;
  std::filesystem::create_directories(p, ec);
  // Errors surface when the writers fail to open; nothing to do here.
}

struct Args {
  std::string symbol = "BTCUSDT";
  std::string out_dir = "t2-runs";
  int seconds = 60;
  std::string ws_host = "data-stream.binance.vision";
  int ws_port = 9443;
  std::string rest_host = "data-api.binance.vision";
};

Args parse_args(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    const std::string k = argv[i];
    const bool has_val = i + 1 < argc;
    if (k == "--symbol" && has_val) a.symbol = argv[++i];
    else if (k == "--out" && has_val) a.out_dir = argv[++i];
    else if (k == "--seconds" && has_val) a.seconds = std::atoi(argv[++i]);
    else if (k == "--ws-host" && has_val) a.ws_host = argv[++i];
    else if (k == "--ws-port" && has_val) a.ws_port = std::atoi(argv[++i]);
    else if (k == "--rest-host" && has_val) a.rest_host = argv[++i];
    else {
      std::fprintf(stderr,
                   "usage: aegis_t2_driver [--symbol BTCUSDT] [--out DIR] "
                   "[--seconds N] [--ws-host H] [--ws-port P] [--rest-host H]\n");
      std::exit(2);
    }
  }
  return a;
}

// Live-verified instrument constraints (exchangeInfo probe 2026-12-01,
// docs/T2_PROTOCOL_NOTE.md; scale 8). Unlisted symbols get the BTCUSDT
// profile and a printed warning — a constraint miss is a visible reject,
// never a silent rounding.
aegis::TradeInstrument instrument_for(const std::string& symbol, bool* known) {
  aegis::TradeInstrument i;
  i.tick_size = 1000000;           // 0.01
  i.min_price = 1000000;           // 0.01
  i.max_price = 100000000000000;   // 1,000,000
  i.max_qty = 900000000000;        // 9000
  if (symbol == "BTCUSDT") {
    i.lot_step = 1000;             // 0.00001
    i.min_qty = 1000;
    *known = true;
  } else if (symbol == "ETHUSDT") {
    i.lot_step = 10000;            // 0.0001
    i.min_qty = 10000;
    *known = true;
  } else {
    i.lot_step = 1000;
    i.min_qty = 1000;
    *known = false;
  }
  return i;
}

void sleep_ms(int ms) {
  struct timespec ts {static_cast<time_t>(ms / 1000),
                      static_cast<long>(ms % 1000) * 1000000L};
  nanosleep(&ts, nullptr);
}

}  // namespace

namespace aegis::t2 {

// Live REST backfill: /api/v3/aggTrades?symbol=S&fromId=N&limit=M over
// the G4 transport stack (CR-3: OpenSSL + POSIX only). Bounded retries
// with the documented REST ladder + full jitter; Retry-After honored on
// 429/418. Every successful body is handed to the adapter for verbatim
// raw capture BEFORE the rows are returned (single-writer discipline:
// fetch_from runs on the WS thread, inside on_ws_message).
class LiveTradeGapSource final : public TradeGapSource {
 public:
  LiveTradeGapSource(BinanceConfig cfg, TradeInstrument inst,
                      std::string host, TradeAdapter* adapter,
                      std::ofstream* sidecar)
      : cfg_(cfg), inst_(inst), host_(std::move(host)),
        adapter_(adapter), sidecar_(sidecar) {
    std::srand(static_cast<unsigned>(std::time(nullptr)));
  }

  void set_adapter(TradeAdapter* a) { adapter_ = a; }

  bool fetch_from(std::uint64_t from_id, std::uint32_t limit,
                  std::vector<TradeEvent>* out) override {
    const std::string path =
        "/api/v3/aggTrades?symbol=" + cfg_.symbol + "&fromId=" +
        std::to_string(from_id) + "&limit=" + std::to_string(limit);
    for (int attempt = 0; attempt < 3; ++attempt) {
      if (attempt > 0) {
        const int delay = aegis::g4::rest_backoff_ms(
            attempt - 1, [] { return static_cast<double>(std::rand()) /
                                       static_cast<double>(RAND_MAX); });
        sleep_ms(delay);
      }
      try {
        const http::HttpResponse resp = transport_.get(host_, path);
        if (resp.status == 200) {
          if (adapter_ != nullptr)
            adapter_->note_backfill_page(from_id, limit, resp.body);
          return parse_aggtrade_rest_body(resp.body, cfg_, inst_, out) ==
                 TradeFrameError::Ok;
        }
        if (resp.status == 429 || resp.status == 418) {
          if (sidecar_ != nullptr) {
            *sidecar_ << "backfill\tstatus_" << resp.status << "\tattempt "
                     << attempt << '\n';
            sidecar_->flush();
          }
          if (resp.has("retry-after")) {
            const int ra = std::atoi(resp.header("retry-after").c_str());
            if (ra > 0) sleep_ms(ra > 60 ? 60000 : ra * 1000);
          }
          continue;  // retryable: rate limited
        }
        if (sidecar_ != nullptr) {
          *sidecar_ << "backfill\tstatus_" << resp.status
                    << "\tnon_retryable\n";
          sidecar_->flush();
        }
        return false;  // 4xx/5xx other than rate limits: fail-closed
      } catch (const std::exception& e) {
        if (sidecar_ != nullptr) {
          *sidecar_ << "backfill\ttransport_error\t" << e.what()
                    << "\tattempt " << attempt << '\n';
          sidecar_->flush();
        }
        // Transport errors (DNS, TLS, timeout) are retryable.
      }
    }
    return false;  // exhausted: the sequencer fail-closes
  }

 private:
  BinanceConfig cfg_;
  TradeInstrument inst_;
  std::string host_;
  TradeAdapter* adapter_ = nullptr;
  std::ofstream* sidecar_ = nullptr;
  aegis::g4::LiveRestTransport transport_;
};

int run_driver(int argc, char** argv) {
  const Args a = parse_args(argc, argv);

  const std::string lower_symbol = [](std::string s) {
    for (char& c : s)
      if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
  }(a.symbol);

  const std::filesystem::path run_dir =
      std::filesystem::path(a.out_dir) / ("run-" + utc_stamp());
  mkdirs(run_dir);

  bool inst_known = false;
  const BinanceConfig cfg{a.symbol, 8, 8};
  const TradeInstrument inst = instrument_for(a.symbol, &inst_known);
  if (!inst_known)
    std::fprintf(stderr,
                 "t2_driver: warning: no live-verified instrument profile "
                 "for %s — using the BTCUSDT numeric constraints\n",
                 a.symbol.c_str());

  // Driver-side diagnostics (ws/backfill lines); the adapter owns
  // trade_sidecar.log exclusively (receive-time evidence, non-canonical).
  std::ofstream sidecar(run_dir / "driver_sidecar.tsv", std::ios::app);

  LiveTradeGapSource gaps(cfg, inst, a.rest_host, nullptr, &sidecar);

  TradeAdapter::Options opt;
  opt.log_path = (run_dir / "trades.log").string();
  opt.trace_path = (run_dir / "trade.trace").string();
  opt.final_path = (run_dir / "trade.final").string();
  opt.raw_path = (run_dir / "raw_capture.log").string();
  opt.sidecar_path = (run_dir / "trade_sidecar.log").string();
  TradeAdapter adapter(cfg, inst, &gaps, opt);
  gaps.set_adapter(&adapter);

  // --- WS shell → adapter ---------------------------------------------------
  g4::WsShell::Options wopt;
  wopt.host = a.ws_host;
  wopt.port = a.ws_port;
  wopt.path = "/ws/" + lower_symbol + "@aggTrade";
  wopt.watchdog_ms = 30000;
  wopt.sidecar = [&sidecar](const std::string& line) {
    sidecar << "ws\t" << line << '\n';
    sidecar.flush();
  };
  wopt.make_transport = [&a]() -> std::unique_ptr<g4::ByteTransport> {
    auto t = std::make_unique<g4::TlsByteTransport>();
    if (!t->connect(a.ws_host, a.ws_port, 5)) return nullptr;
    return t;
  };

  g4::WsCallbacks cb;
  std::uint64_t frames = 0;
  cb.on_open = [&adapter]() { adapter.on_ws_connected(); };
  cb.on_text = [&](std::string_view raw) {
    adapter.on_ws_message(raw);
    // Periodic flush on the SAME thread (single-threaded core discipline).
    if (++frames % 200 == 0) adapter.flush_artifacts();
  };
  cb.on_close = [&adapter, &sidecar](const std::string& reason) {
    adapter.on_ws_disconnected();
    sidecar << "ws\tdisconnected\t" << reason << '\n';
    sidecar.flush();
  };

  // --- signals + run clock --------------------------------------------------
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  g4::WsShell shell;
  std::thread ws_thread([&shell, &cb, &wopt]() { shell.run(g_stop, cb, wopt); });

  std::thread clock([&]() {
    const auto end = std::chrono::steady_clock::now() +
                     std::chrono::seconds(a.seconds);
    while (!g_stop.load() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    g_stop.store(true);
  });

  ws_thread.join();
  clock.join();

  // No concurrent access remains: finalize + flush on the main thread.
  adapter.finalize();
  sidecar.flush();

  // --- manifest ------------------------------------------------------------
  const auto& sc = adapter.sequencer().counters();
  const auto& wc = shell.counters();
  std::ofstream m(run_dir / "manifest.json");
  m << "{\n";
  m << "  \"symbol\": \"" << a.symbol << "\",\n";
  m << "  \"sequencer_state\": \""
    << aegis::trade_seq_state_name(adapter.sequencer().state()) << "\",\n";
  m << "  \"first_a\": " << adapter.sequencer().first_a() << ",\n";
  m << "  \"last_a\": " << adapter.sequencer().last_a() << ",\n";
  m << "  \"next_a\": " << adapter.sequencer().next_a() << ",\n";
  m << "  \"ws_events\": " << sc.ws_events << ",\n";
  m << "  \"rest_rows\": " << sc.rest_rows << ",\n";
  m << "  \"ws_accepted\": " << sc.ws_accepted << ",\n";
  m << "  \"rest_accepted\": " << sc.rest_accepted << ",\n";
  m << "  \"duplicates\": " << sc.duplicates << ",\n";
  m << "  \"gaps_opened\": " << sc.gaps_opened << ",\n";
  m << "  \"gap_pages\": " << sc.gap_pages << ",\n";
  m << "  \"overshoot_dropped\": " << sc.overshoot_dropped << ",\n";
  m << "  \"discontinuities\": " << sc.discontinuities << ",\n";
  m << "  \"fetch_failures\": " << sc.fetch_failures << ",\n";
  m << "  \"recovery_bounds\": " << sc.recovery_bounds << ",\n";
  m << "  \"invalid_dropped\": " << sc.invalid_dropped << ",\n";
  m << "  \"frames_rejected\": " << adapter.frames_rejected() << ",\n";
  m << "  \"ws_connections\": " << wc.connections << ",\n";
  m << "  \"ws_disconnects\": " << wc.disconnects << ",\n";
  m << "  \"ws_text_frames\": " << wc.text_frames << ",\n";
  m << "  \"ws_watchdogs\": " << wc.watchdogs << ",\n";
  m << "  \"artifacts_ok\": " << (adapter.artifacts_ok() ? "true" : "false")
    << "\n}\n";

  std::printf("T2 run complete: %s\n", run_dir.string().c_str());
  std::printf("  state=%s first=%llu last=%llu next=%llu\n",
              aegis::trade_seq_state_name(adapter.sequencer().state()),
              static_cast<unsigned long long>(adapter.sequencer().first_a()),
              static_cast<unsigned long long>(adapter.sequencer().last_a()),
              static_cast<unsigned long long>(adapter.sequencer().next_a()));
  std::printf("  accepted: ws=%llu rest=%llu dup=%llu gaps=%llu pages=%llu "
              "overshoot=%llu\n",
              static_cast<unsigned long long>(sc.ws_accepted),
              static_cast<unsigned long long>(sc.rest_accepted),
              static_cast<unsigned long long>(sc.duplicates),
              static_cast<unsigned long long>(sc.gaps_opened),
              static_cast<unsigned long long>(sc.gap_pages),
              static_cast<unsigned long long>(sc.overshoot_dropped));
  std::printf("  fail-closed counters: discontinuities=%llu "
              "fetch_failures=%llu recovery_bounds=%llu rejects=%llu\n",
              static_cast<unsigned long long>(sc.discontinuities),
              static_cast<unsigned long long>(sc.fetch_failures),
              static_cast<unsigned long long>(sc.recovery_bounds),
              static_cast<unsigned long long>(adapter.frames_rejected()));
  std::printf("  ws: connections=%llu frames=%llu disconnects=%llu watchdogs=%llu\n",
              static_cast<unsigned long long>(wc.connections),
              static_cast<unsigned long long>(wc.text_frames),
              static_cast<unsigned long long>(wc.disconnects),
              static_cast<unsigned long long>(wc.watchdogs));

  const bool seq_ok = adapter.sequencer().state() != TradeSeqState::Invalid;
  const bool counters_ok = sc.discontinuities == 0 && sc.fetch_failures == 0 &&
                           sc.recovery_bounds == 0;
  const bool saw_trades = (sc.ws_accepted + sc.rest_accepted) > 0;
  return adapter.artifacts_ok() && seq_ok && counters_ok && saw_trades ? 0 : 1;
}

}  // namespace aegis::t2

int main(int argc, char** argv) { return aegis::t2::run_driver(argc, argv); }
