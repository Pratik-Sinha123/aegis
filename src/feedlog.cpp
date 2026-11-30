#include "aegis/feedlog.hpp"

#include <sstream>

namespace aegis {

// Byte-identical to the core property harness formatters (verified by the
// cross-binary replay tests): V line = header index, state, lastUpdateId,
// six counters, both checksums, both level counts.
std::string feed_v_line(std::uint64_t header_line, const DiffSequencer& seq) {
  const L2Book::Checksum c = seq.book().checksum();
  const SyncCounters& k = seq.counters();
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "V\t%llu\t%d\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%zu\t%zu\n",
                static_cast<unsigned long long>(header_line),
                static_cast<int>(seq.state()),
                static_cast<unsigned long long>(seq.last_update_id()),
                static_cast<unsigned long long>(k.snapshots_applied),
                static_cast<unsigned long long>(k.diffs_applied),
                static_cast<unsigned long long>(k.stale_dropped),
                static_cast<unsigned long long>(k.resyncs),
                static_cast<unsigned long long>(k.malformed),
                static_cast<unsigned long long>(k.resync_exhausted),
                static_cast<unsigned long long>(c.bid_pxq),
                static_cast<unsigned long long>(c.ask_pxq),
                c.n_bids, c.n_asks);
  return buf;
}

std::string feed_final_state_text(const DiffSequencer& seq) {
  const SyncCounters& k = seq.counters();
  std::ostringstream out;
  out << "F\t" << static_cast<int>(seq.state()) << '\t'
      << seq.last_update_id() << '\t' << k.snapshots_applied << '\t'
      << k.diffs_applied << '\t' << k.stale_dropped << '\t' << k.resyncs << '\t'
      << k.malformed << '\t' << k.resync_exhausted << '\n';
  for (const L2Level& l : seq.book().levels(Side::Buy)) {
    out << "B\t" << l.price << '\t' << l.qty << '\n';
  }
  for (const L2Level& l : seq.book().levels(Side::Sell)) {
    out << "A\t" << l.price << '\t' << l.qty << '\n';
  }
  return out.str();
}

}  // namespace aegis
