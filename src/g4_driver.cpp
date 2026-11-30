// G4 T5 — the live driver (G4_DESIGN.md v1.1 §2). Owns the shell threads,
// wires WsShell → BinanceConnector (the frozen translate-and-log surface),
// RestSnapshotShell → SnapshotSource, enforces the run clock and signals,
// flushes artifacts, and writes the run manifest. The driver NEVER
// sequences, parses venue frames or mutates the book directly.

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include <chrono>
#include <ctime>

#include "aegis/binance.hpp"
#include "aegis/rest_shell.hpp"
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
  std::string out_dir = "g4-runs";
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
                   "usage: aegis_g4_driver [--symbol BTCUSDT] [--out DIR] "
                   "[--seconds N] [--ws-host H] [--ws-port P] [--rest-host H]\n");
      std::exit(2);
    }
  }
  return a;
}

}  // namespace

namespace aegis::g4 {

int run_driver(int argc, char** argv) {
  const Args a = parse_args(argc, argv);

  const std::string lower_symbol = [] (std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
  }(a.symbol);

  const std::filesystem::path run_dir =
      std::filesystem::path(a.out_dir) / ("run-" + utc_stamp());
  const std::filesystem::path rest_dir = run_dir / "rest";
  mkdirs(rest_dir);

  // --- frozen core + connector ---------------------------------------------
  const BinanceConfig cfg{a.symbol, 8, 8};
  L2Book book;

  // --- REST shell: verbatim capture + sidecar ------------------------------
  // Driver-side diagnostics (rest/ws/anchor/post_anchor/dup_parse lines)
  // live in driver_sidecar.tsv. sidecar.tsv is owned EXCLUSIVELY by the
  // frozen connector's latency sidecar (fopen "w", positional writes) —
  // a second append handle to the same file corrupts both streams.
  std::ofstream sidecar(run_dir / "driver_sidecar.tsv", std::ios::app);
  int rest_seq = 0;
  RestSnapshotShell::Options ropt;
  ropt.host = a.rest_host;
  ropt.capture = [&rest_seq, &rest_dir](const std::string& body) {
    char name[32];
    std::snprintf(name, sizeof(name), "%03d-snapshot.json", ++rest_seq);
    std::ofstream(rest_dir / name, std::ios::binary)
        .write(body.data(), static_cast<std::streamsize>(body.size()));
  };
  ropt.sidecar = [&sidecar](const std::string& line) {
    sidecar << "rest\t" << line << '\n';
    sidecar.flush();
  };
  auto rest_transport = std::make_unique<LiveRestTransport>();
  RestSnapshotShell rest(cfg, rest_transport.get(), ropt);

  // --- connector (frozen translate-and-log surface) --------------------------
  BinanceConnector::Options copt;
  copt.log_path = (run_dir / "feed.log").string();
  copt.trace_path = (run_dir / "feed.trace").string();
  copt.final_path = (run_dir / "final.state").string();
  copt.raw_path = (run_dir / "raw.jsonl").string();
  copt.sidecar_path = (run_dir / "sidecar.tsv").string();
  BinanceConnector connector(cfg, book, &rest, copt);

  // --- WS shell → connector -------------------------------------------------
  WsShell::Options wopt;
  wopt.host = a.ws_host;
  wopt.port = a.ws_port;
  wopt.path = "/ws/" + lower_symbol + "@depth@100ms";
  wopt.watchdog_ms = 30000;
  wopt.sidecar = [&sidecar](const std::string& line) {
    sidecar << "ws\t" << line << '\n';
    sidecar.flush();
  };
  wopt.make_transport = [&a]() -> std::unique_ptr<ByteTransport> {
    auto t = std::make_unique<TlsByteTransport>();
    if (!t->connect(a.ws_host, a.ws_port, 5)) return nullptr;
    return t;
  };

  WsCallbacks cb;
  std::uint64_t frames = 0;

  // --- post-anchor completion window state (protocol v1.1 §6) -------------
  // Phase 1 (capture) ends when the clock fires; finalize() then runs on
  // the WS thread BETWEEN the last pre-anchor frame and the first
  // post-anchor frame (the core stays single-threaded). Post-finalize
  // frames are routed to raw + sidecar only, status `post_anchor` —
  // never fed into the frozen connector. The window completes at the
  // first frame with u >= L2 plus 3 more frames; without such a frame
  // within 120 s the run is marked FAILED_ANCHOR_WINDOW.
  std::atomic<bool> capture_over{false};
  std::atomic<bool> window_done{false};
  std::atomic<bool> window_failed{false};
  bool finalized = false;            // ws-thread only after phase 1
  std::uint64_t anchor_L2 = 0;       // trailing-anchor lastUpdateId
  std::uint64_t boundary_u = 0;      // first post-anchor frame with u >= L2
  int after_boundary = 0;            // frames captured past the boundary
  std::uint64_t post_frames = 0;     // all post-anchor frames captured
  std::ofstream raw_append;         // ws-thread only
  std::chrono::steady_clock::time_point window_start{};

  cb.on_open = [&connector, &capture_over]() {
    if (!capture_over.load()) connector.on_ws_connected();
  };
  cb.on_text = [&](std::string_view raw) {
    if (!capture_over.load()) {
      connector.on_ws_message(raw);
      // Periodic flush on the SAME thread (the core is single-threaded by
      // design; the driver never calls into the connector concurrently).
      if (++frames % 50 == 0) connector.flush_artifacts();
      // Driver-side duplicate-parse sample (T6 cross-check): every 100th
      // frame is re-parsed outside the canonical path and timed; timing
      // evidence only, never fed anywhere.
      if (frames % 100 == 0) {
        const auto t0 = std::chrono::steady_clock::now();
        BinanceDepthEvent dup;
        const bool ok =
            parse_depth_message(raw, cfg, &dup) == BinanceFrameError::Ok;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        sidecar << "dup_parse\t" << us << "\t" << (ok ? "ok" : "reject")
                << '\n';
        sidecar.flush();
      }
      return;
    }

    // ---- post-anchor window (ws thread) --------------------------------
    if (!finalized) {
      connector.finalize();
      connector.flush_artifacts();
      anchor_L2 = connector.sequencer().last_update_id();
      finalized = true;
      raw_append.open(run_dir / "raw.jsonl", std::ios::app);
      window_start = std::chrono::steady_clock::now();
      sidecar << "anchor\tfinalized\tL2=" << anchor_L2 << '\n';
      sidecar.flush();
    }
    ++post_frames;
    raw_append << raw << '\n';
    raw_append.flush();

    // Minimal frame read for window control ONLY (protocol §6 assigns the
    // window bookkeeping to the driver; no sequencing, no book mutation).
    BinanceDepthEvent ev;
    const bool ok =
        parse_depth_message(raw, cfg, &ev) == BinanceFrameError::Ok;
    if (ok) {
      sidecar << "post_anchor\tU=" << ev.U << "\tu=" << ev.u;
    } else {
      sidecar << "post_anchor\tparse_failed";
    }
    sidecar << '\n';
    sidecar.flush();

    if (ok && boundary_u == 0 && ev.u >= anchor_L2) boundary_u = ev.u;
    if (boundary_u != 0 && ev.u >= boundary_u) ++after_boundary;
    if (boundary_u != 0 && after_boundary >= 3) {
      window_done.store(true);
      g_stop.store(true);
    }
  };
  cb.on_close = [&connector, &sidecar, &capture_over](const std::string& reason) {
    if (!capture_over.load()) connector.on_ws_disconnected();
    sidecar << "ws\tdisconnected\t" << reason << '\n';
    sidecar.flush();
  };

  // --- signals + run clock --------------------------------------------------
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  WsShell shell;
  std::thread ws_thread([&shell, &cb, &wopt]() { shell.run(g_stop, cb, wopt); });

  std::thread clock([&]() {
    // Phase 1: capture clock.
    const auto cap_end = std::chrono::steady_clock::now() +
                         std::chrono::seconds(a.seconds);
    while (!g_stop.load() && std::chrono::steady_clock::now() < cap_end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    capture_over.store(true);
    // Phase 2 backstop: the anchor window must complete within 120 s
    // (protocol §6 default) — even if no frame ever arrives to trigger
    // the in-callback checks.
    const auto win_end = std::chrono::steady_clock::now() +
                         std::chrono::seconds(120);
    while (!g_stop.load() && !window_done.load() &&
           std::chrono::steady_clock::now() < win_end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!window_done.load()) {
      window_failed.store(true);
      g_stop.store(true);
    }
  });

  ws_thread.join();
  clock.join();

  // --- finalize fallback + artifact flush ----------------------------------
  // If the stream went quiet the WS thread never finalized; do it here
  // (the WS thread has joined — still no concurrent connector access).
  if (!finalized) {
    connector.finalize();
    anchor_L2 = connector.sequencer().last_update_id();
    window_failed.store(true);
  }
  connector.flush_artifacts();
  sidecar.flush();

  // --- manifest ------------------------------------------------------------
  const auto& sc = connector.sequencer().counters();
  const auto& wc = shell.counters();
  std::ofstream m(run_dir / "manifest.json");
  m << "{\n";
  m << "  \"symbol\": \"" << a.symbol << "\",\n";
  m << "  \"symbol_price_scale\": 8, \"symbol_qty_scale\": 8,\n";
  m << "  \"sequencer_state\": \""
    << (connector.sequencer().state() == SyncState::Synced ? "Synced"
        : connector.sequencer().state() == SyncState::Syncing ? "Syncing"
        : "Invalid")
    << "\",\n";
  m << "  \"snapshots_applied\": " << sc.snapshots_applied << ",\n";
  m << "  \"diffs_applied\": " << sc.diffs_applied << ",\n";
  m << "  \"stale_dropped\": " << sc.stale_dropped << ",\n";
  m << "  \"resyncs\": " << sc.resyncs << ",\n";
  m << "  \"malformed\": " << sc.malformed << ",\n";
  m << "  \"resync_exhausted\": " << sc.resync_exhausted << ",\n";
  m << "  \"frames_rejected\": " << connector.frames_rejected() << ",\n";
  m << "  \"ws_connections\": " << wc.connections << ",\n";
  m << "  \"ws_disconnects\": " << wc.disconnects << ",\n";
  m << "  \"ws_text_frames\": " << wc.text_frames << ",\n";
  m << "  \"ws_watchdogs\": " << wc.watchdogs << ",\n";
  m << "  \"rest_snapshots_captured\": " << rest_seq << ",\n";
  m << "  \"rest_attempts\": " << rest.counters().attempts << ",\n";
  // Anchor-window duration (0 when the stream never reached phase 2).
  const double window_s = finalized
      ? std::chrono::duration<double>(
            std::chrono::steady_clock::now() - window_start).count()
      : 0.0;

  m << "  \"artifacts_ok\": " << (connector.artifacts_ok() ? "true" : "false")
    << ",\n";
  m << "  \"anchor_window_completed\": "
    << (window_done.load() ? "true" : "false") << ",\n";
  m << "  \"anchor_window_failed\": "
    << (window_failed.load() ? "true" : "false") << ",\n";
  m << "  \"anchor_window_seconds\": " << window_s << ",\n";
  m << "  \"anchor_L2\": " << anchor_L2 << ",\n";
  m << "  \"anchor_boundary_u\": " << boundary_u << ",\n";
  m << "  \"anchor_frames_after_boundary\": " << after_boundary << ",\n";
  m << "  \"post_anchor_frames\": " << post_frames << "\n}\n";

  std::printf("G4 run complete: %s\n", run_dir.string().c_str());
  std::printf("  state=%s diffs=%llu snapshots=%llu frames_rejected=%llu\n",
              connector.sequencer().state() == SyncState::Synced ? "Synced"
              : connector.sequencer().state() == SyncState::Syncing ? "Syncing"
              : "Invalid",
              static_cast<unsigned long long>(sc.diffs_applied),
              static_cast<unsigned long long>(sc.snapshots_applied),
              static_cast<unsigned long long>(connector.frames_rejected()));
  std::printf("  anchor window: L2=%llu boundary_u=%llu after=%d post=%llu "
              "completed=%s\n",
              static_cast<unsigned long long>(anchor_L2),
              static_cast<unsigned long long>(boundary_u), after_boundary,
              static_cast<unsigned long long>(post_frames),
              window_done.load() ? "yes" : "NO");
  std::printf("  ws: connections=%llu frames=%llu disconnects=%llu watchdogs=%llu\n",
              static_cast<unsigned long long>(wc.connections),
              static_cast<unsigned long long>(wc.text_frames),
              static_cast<unsigned long long>(wc.disconnects),
              static_cast<unsigned long long>(wc.watchdogs));
  return connector.artifacts_ok() && sc.snapshots_applied >= 1 &&
                 sc.diffs_applied >= 1
             ? 0
             : 1;
}

}  // namespace aegis::g4

int main(int argc, char** argv) { return aegis::g4::run_driver(argc, argv); }
