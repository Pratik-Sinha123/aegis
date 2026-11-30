#include "aegis/binance.hpp"

#include <chrono>
#include <cstdlib>

namespace aegis {

namespace {

const JsonValue* json_has(const JsonValue& o, const std::string& key) {
  for (const auto& [k, v] : o.obj) {
    if (k == key) return &v;
  }
  return nullptr;
}

// ------------------------------------------------------------- JSON parser
// Recursive descent over the strict subset (design §1.6). No floating
// point anywhere: numbers are uint64 integers only.

struct JParser {
  std::string_view t;
  std::size_t i = 0;
  int depth = 0;
  std::string err;

  bool fail(const char* m) {
    if (err.empty()) err = m;
    return false;
  }
  void skip_ws() {
    while (i < t.size()) {
      const char c = t[i];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++i; else break;
    }
  }

  bool parse_string(std::string* out) {
    if (i >= t.size() || t[i] != '"') return fail("expected string");
    ++i;
    out->clear();
    while (i < t.size()) {
      const unsigned char c = static_cast<unsigned char>(t[i]);
      if (c == '"') {
        ++i;
        return true;
      }
      if (c < 0x20) return fail("control character in string");
      if (c == '\\') {
        ++i;
        if (i >= t.size()) return fail("unterminated escape");
        const char e = t[i];
        switch (e) {
          case '"': out->push_back('"'); break;
          case '\\': out->push_back('\\'); break;
          case '/': out->push_back('/'); break;
          case 'b': out->push_back('\b'); break;
          case 'f': out->push_back('\f'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          case 'u': {
            ++i;
            unsigned cp = 0;
            for (int h = 0; h < 4; ++h) {
              if (i >= t.size()) return fail("truncated unicode escape");
              const char x = t[i];
              unsigned d;
              if (x >= '0' && x <= '9') d = static_cast<unsigned>(x - '0');
              else if (x >= 'a' && x <= 'f') d = static_cast<unsigned>(x - 'a' + 10);
              else if (x >= 'A' && x <= 'F') d = static_cast<unsigned>(x - 'A' + 10);
              else return fail("bad unicode escape");
              cp = cp * 16 + d;
              ++i;
            }
            --i;  // the loop's ++i below lands here
            // Surrogate pairs; lone surrogates rejected.
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (i + 6 < t.size() && t[i + 1] == '\\' && t[i + 2] == 'u') {
                unsigned lo = 0;
                bool ok = true;
                for (int h = 0; h < 4 && ok; ++h) {
                  const char x = t[i + 3 + h];
                  unsigned d;
                  if (x >= '0' && x <= '9') d = static_cast<unsigned>(x - '0');
                  else if (x >= 'a' && x <= 'f') d = static_cast<unsigned>(x - 'a' + 10);
                  else if (x >= 'A' && x <= 'F') d = static_cast<unsigned>(x - 'A' + 10);
                  else ok = false;
                  if (ok) lo = lo * 16 + d;
                }
                if (!ok || lo < 0xDC00 || lo > 0xDFFF)
                  return fail("lone high surrogate");
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
              } else {
                return fail("lone high surrogate");
              }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return fail("lone low surrogate");
            }
            if (cp < 0x80) {
              out->push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
              out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
              out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default:
            return fail("bad escape");
        }
        ++i;
        continue;
      }
      out->push_back(static_cast<char>(c));
      ++i;
    }
    return fail("unterminated string");
  }

  bool parse_number(std::uint64_t* out) {
    if (i >= t.size()) return fail("expected number");
    const char c = t[i];
    if (c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
      return fail("non-integer number");  // strict subset (design §1.6)
    if (c < '0' || c > '9') return fail("expected number");
    std::uint64_t v = 0;
    const std::size_t start = i;
    while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
      const std::uint64_t d = static_cast<std::uint64_t>(t[i] - '0');
      if (v > (UINT64_MAX - d) / 10) return fail("number overflow");
      v = v * 10 + d;
      ++i;
    }
    if (i < t.size() && (t[i] == '.' || t[i] == 'e' || t[i] == 'E'))
      return fail("non-integer number");
    if (i - start > 1 && t[start] == '0') return fail("leading zero");
    *out = v;
    return true;
  }

  bool parse_value(JsonValue* v) {
    if (++depth > 64) return fail("nesting too deep");
    skip_ws();
    if (i >= t.size()) {
      --depth;
      return fail("unexpected end of input");
    }
    const char c = t[i];
    if (c == '{') {
      v->type = JsonValue::Type::Object;
      ++i;
      skip_ws();
      if (i < t.size() && t[i] == '}') {
        ++i;
        --depth;
        return true;
      }
      for (;;) {
        skip_ws();
        std::string key;
        if (!parse_string(&key)) {
          --depth;
          return false;
        }
        skip_ws();
        if (i >= t.size() || t[i] != ':') {
          --depth;
          return fail("expected ':'");
        }
        ++i;
        JsonValue child;
        if (!parse_value(&child)) {
          --depth;
          return false;
        }
        if (json_has(*v, key) == nullptr)
          v->obj.emplace_back(std::move(key), std::move(child));
        skip_ws();
        if (i < t.size() && t[i] == ',') {
          ++i;
          continue;
        }
        if (i < t.size() && t[i] == '}') {
          ++i;
          break;
        }
        --depth;
        return fail("expected ',' or '}'");
      }
      --depth;
      return true;
    }
    if (c == '[') {
      v->type = JsonValue::Type::Array;
      ++i;
      skip_ws();
      if (i < t.size() && t[i] == ']') {
        ++i;
        --depth;
        return true;
      }
      for (;;) {
        JsonValue child;
        if (!parse_value(&child)) {
          --depth;
          return false;
        }
        v->arr.push_back(std::move(child));
        skip_ws();
        if (i < t.size() && t[i] == ',') {
          ++i;
          continue;
        }
        if (i < t.size() && t[i] == ']') {
          ++i;
          break;
        }
        --depth;
        return fail("expected ',' or ']'");
      }
      --depth;
      return true;
    }
    if (c == '"') {
      v->type = JsonValue::Type::String;
      const bool ok = parse_string(&v->str_v);
      --depth;
      return ok;
    }
    if (c == 't' || c == 'f') {
      const char* lit = (c == 't') ? "true" : "false";
      const std::size_t n = (c == 't') ? 4 : 5;
      if (t.size() - i < n || t.substr(i, n) != lit) {
        --depth;
        return fail("bad literal");
      }
      v->type = JsonValue::Type::Bool;
      v->bool_v = (c == 't');
      i += n;
      --depth;
      return true;
    }
    if (c == 'n') {
      if (t.size() - i < 4 || t.substr(i, 4) != "null") {
        --depth;
        return fail("bad literal");
      }
      v->type = JsonValue::Type::Null;
      i += 4;
      --depth;
      return true;
    }
    v->type = JsonValue::Type::Number;
    const bool ok = parse_number(&v->num_v);
    --depth;
    return ok;
  }
};

}  // namespace

bool json_parse(std::string_view text, JsonValue* out, std::string* err) {
  JParser p{text, 0, 0, {}};  // t, i, depth, err — all explicit, no -Wmissing-field-initializers
  JsonValue v;
  if (!p.parse_value(&v)) {
    if (err != nullptr) *err = p.err.empty() ? "parse error" : p.err;
    return false;
  }
  p.skip_ws();
  if (p.i != p.t.size()) {
    if (err != nullptr) *err = "trailing garbage";
    return false;
  }
  *out = std::move(v);
  return true;
}

// ------------------------------------------------------ message validation

namespace {

const JsonValue* get_num(const JsonValue& o, const char* key) {
  const JsonValue* v = json_has(o, key);
  if (v == nullptr || v->type != JsonValue::Type::Number) return nullptr;
  return v;
}

// b/a arrays -> levels. Every element must be a [priceString, qtyString]
// pair with syntactically valid decimals; all-or-nothing (design §1.4).
bool parse_levels(const JsonValue& arr, const BinanceConfig& cfg,
                  std::vector<L2Level>* out) {
  if (arr.type != JsonValue::Type::Array) return false;
  out->clear();
  for (const JsonValue& el : arr.arr) {
    if (el.type != JsonValue::Type::Array || el.arr.size() != 2) return false;
    const JsonValue& pj = el.arr[0];
    const JsonValue& qj = el.arr[1];
    if (pj.type != JsonValue::Type::String || qj.type != JsonValue::Type::String)
      return false;
    bool ok = false;
    const std::int64_t px = parse_decimal_scaled(pj.str_v.c_str(), cfg.price_scale, &ok);
    if (!ok || px < 0) return false;
    const std::int64_t qty = parse_decimal_scaled(qj.str_v.c_str(), cfg.qty_scale, &ok);
    if (!ok || qty < 0) return false;  // qty 0 (level delete) is fine
    out->push_back(L2Level{static_cast<PriceTicks>(px), static_cast<QuantityLots>(qty)});
  }
  return true;
}

std::uint64_t now_ns() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

}  // namespace

BinanceFrameError parse_depth_message(std::string_view raw, const BinanceConfig& cfg,
                                      BinanceDepthEvent* out) {
  JsonValue root;
  std::string err;
  if (!json_parse(raw, &root, &err)) return BinanceFrameError::BadJson;
  if (root.type != JsonValue::Type::Object) return BinanceFrameError::NotDepthUpdate;

  const JsonValue* e = json_has(root, "e");
  if (e == nullptr || e->type != JsonValue::Type::String || e->str_v != "depthUpdate")
    return BinanceFrameError::NotDepthUpdate;
  const JsonValue* s = json_has(root, "s");
  if (s == nullptr || s->type != JsonValue::Type::String || s->str_v != cfg.symbol)
    return BinanceFrameError::WrongSymbol;

  const JsonValue* U = get_num(root, "U");
  if (U == nullptr) return BinanceFrameError::MissingField;
  const JsonValue* u = get_num(root, "u");
  if (u == nullptr) return BinanceFrameError::MissingField;
  const JsonValue* E = get_num(root, "E");
  if (E == nullptr) return BinanceFrameError::MissingField;
  const JsonValue* b = json_has(root, "b");
  if (b == nullptr) return BinanceFrameError::MissingField;
  const JsonValue* a = json_has(root, "a");
  if (a == nullptr) return BinanceFrameError::MissingField;

  BinanceDepthEvent ev;
  ev.E = E->num_v;
  ev.U = U->num_v;
  ev.u = u->num_v;
  if (!parse_levels(*b, cfg, &ev.bids)) return BinanceFrameError::BadLevel;
  if (!parse_levels(*a, cfg, &ev.asks)) return BinanceFrameError::BadLevel;
  // No u >= U check and no price floor here: those are frozen sequencer /
  // L2Book decisions — real frames keep their real data (design §1.4).
  *out = std::move(ev);
  return BinanceFrameError::Ok;
}

bool parse_snapshot_body(std::string_view raw, const BinanceConfig& cfg,
                         FeedSnapshot* out, std::string* err) {
  JsonValue root;
  if (!json_parse(raw, &root, err)) return false;
  if (root.type != JsonValue::Type::Object) {
    if (err != nullptr) *err = "snapshot body not an object";
    return false;
  }
  const JsonValue* L = get_num(root, "lastUpdateId");
  if (L == nullptr) {
    if (err != nullptr) *err = "missing lastUpdateId";
    return false;
  }
  const JsonValue* bids = json_has(root, "bids");
  const JsonValue* asks = json_has(root, "asks");
  if (bids == nullptr || asks == nullptr) {
    if (err != nullptr) *err = "missing bids/asks";
    return false;
  }
  FeedSnapshot snap;
  snap.last_update_id = L->num_v;
  if (!parse_levels(*bids, cfg, &snap.bids) || !parse_levels(*asks, cfg, &snap.asks)) {
    if (err != nullptr) *err = "bad snapshot level";
    return false;
  }
  *out = std::move(snap);
  return true;
}

// ------------------------------------------------------------ the connector

BinanceConnector::BinanceConnector(const BinanceConfig& cfg, L2Book& book,
                                     SnapshotSource* rest, const Options& opt)
    : cfg_(cfg),
      book_(book),
      log_(opt.log_path),
      trace_(opt.trace_path),
      final_path_(opt.final_path),
      source_(*rest, log_),
      seq_(book, &source_) {
  if (!opt.raw_path.empty()) raw_ = std::fopen(opt.raw_path.c_str(), "w");
  if (!opt.sidecar_path.empty()) sidecar_ = std::fopen(opt.sidecar_path.c_str(), "w");
}

bool BinanceConnector::artifacts_ok() const {
  return log_.ok() && trace_.ok();
}

void BinanceConnector::on_ws_connected() {
  if (started_) return;  // reconnect: no sequencer action (design §1.3)
  started_ = true;
  seq_.start();  // fetch + apply snapshot -> S record
  trace_.v(log_.header_lines(), seq_);
}

void BinanceConnector::on_ws_disconnected() {
  // Sidecar only (design §1.3): the frozen continuity rules resync
  // fail-closed on the first post-reconnect frame.
}

void BinanceConnector::on_ws_message(std::string_view raw) {
  const std::uint64_t arrival = (sidecar_ != nullptr) ? now_ns() : 0;
  if (raw_ != nullptr) {
    std::fwrite(raw.data(), 1, raw.size(), raw_);
    std::fputc('\n', raw_);
  }
  if (!started_) {
    // Frozen drive order (design §1.2). A frame here cannot be logged
    // replayably (the log must begin with the start() snapshot), so this
    // is a programming error: fail loudly, never silently.
    std::fprintf(stderr,
                 "FATAL: on_ws_message before on_ws_connected (M3_LIVE_DESIGN 1.2)\n");
    std::abort();
  }

  BinanceDepthEvent ev;
  const BinanceFrameError st = parse_depth_message(raw, cfg_, &ev);
  if (st != BinanceFrameError::Ok) {
    ++rejected_;
    // Frozen sentinel (design §1.4): u < U, no levels -> malformed +
    // resync through the frozen path, byte-replayable and ledger-visible.
    log_.diff(1, 0, {}, {});
    const std::uint64_t line = log_.header_lines();  // before any resync S
    seq_.on_diff(1, 0, {}, {});
    trace_.v(line, seq_);
    if (sidecar_ != nullptr)
      std::fprintf(sidecar_, "T\t%llu\t0\t%d\n",
                   static_cast<unsigned long long>(arrival), static_cast<int>(st));
    return;
  }

  log_.diff(ev.U, ev.u, ev.bids, ev.asks);
  const std::uint64_t line = log_.header_lines();  // before any resync S
  seq_.on_diff(ev.U, ev.u, ev.bids, ev.asks);
  trace_.v(line, seq_);
  if (sidecar_ != nullptr)
    std::fprintf(sidecar_, "T\t%llu\t%llu\t0\n",
                 static_cast<unsigned long long>(arrival),
                 static_cast<unsigned long long>(ev.E));
}

void BinanceConnector::flush_artifacts() {
  log_.flush();
  trace_.flush();
  if (raw_ != nullptr) std::fflush(raw_);
  if (sidecar_ != nullptr) std::fflush(sidecar_);
}

void BinanceConnector::finalize() {
  seq_.force_resync();  // the anchor snapshot — a real second REST fetch live
  trace_.v(log_.header_lines(), seq_);
  const std::string text = feed_final_state_text(seq_);
  std::FILE* f = std::fopen(final_path_.c_str(), "w");
  if (f == nullptr) {
    std::fprintf(stderr, "FATAL: cannot write final state %s\n", final_path_.c_str());
    std::abort();
  }
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
  if (raw_ != nullptr) std::fflush(raw_);
  if (sidecar_ != nullptr) std::fflush(sidecar_);
}

}  // namespace aegis
