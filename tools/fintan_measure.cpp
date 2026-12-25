//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// fintan_measure: index and query rates and latency, measured, not asserted (design 7). Its own composition root: it
// wires the index service over the in-memory store and a source of generated corpora, and names the steady clock.
// Two shapes: many small indexes, as a mail host has, and one large index in several shards.
//
//   fintan_measure [seed]

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/index/indexes.h"
#include "fintan/index/source.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_store.h"
#include "fintan/test/generator.h"

namespace {

using fintan::index::Change;
using fintan::index::Changes;
using fintan::index::Indexes;
using fintan::index::IndexesBounds;
using fintan::test::differential::Generator;
using Clock = std::chrono::steady_clock;

// Each index's changes in order; a cursor is the count given before it, in decimal.
class MemorySource final : public fintan::index::DocumentSource {
 public:
  Changes changes_since(std::string_view index, std::string_view cursor, std::size_t limit) override {
    const auto& all = changes[std::string(index)];
    const std::size_t from = cursor.empty() ? 0 : std::stoul(std::string(cursor));
    Changes out;
    for (std::size_t i = from; i < all.size() && out.changes.size() < limit; ++i) out.changes.push_back(all[i]);
    out.next = std::to_string(from + out.changes.size());
    return out;
  }

  std::map<std::string, std::vector<Change>> changes;
};

double seconds_since(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

// Ticks, a second of the host's clock apart, until every shard of every index has committed its whole stream.
std::size_t tick_until_committed(Indexes& indexes, const MemorySource& source, std::int64_t& now_ms) {
  std::size_t ticks = 0;
  for (;;) {
    indexes.tick(now_ms);
    now_ms += 1000;
    ++ticks;
    bool done = true;
    for (const auto& [name, changes] : source.changes) {
      const auto cursors = indexes.committed(name);
      for (const auto& cursor : *cursors) done = done && cursor == std::to_string(changes.size());
    }
    if (done) return ticks;
  }
}

struct Shape {
  const char* label;
  std::size_t indexes;
  std::size_t documents;  // per index
  std::size_t shards;     // per index
  std::size_t queries;
};

void measure(const Shape& shape, std::uint64_t seed) {
  fintan::test::FakeCluster cluster;
  fintan::test::FakeNode node(cluster, "n1");
  MemorySource source;
  IndexesBounds bounds;
  bounds.readers = std::max<std::size_t>(shape.indexes, 1);
  fintan::test::InlineBackground at_once;  // merges within the tick, as the measured rates assume
  Indexes indexes(node, node, node, at_once, source, bounds);

  std::vector<std::string> names;
  std::size_t documents = 0;
  for (std::size_t i = 0; i < shape.indexes; ++i) {
    names.push_back("idx" + std::to_string(i));
    indexes.create(names.back(), fintan::test::differential::schema(), shape.shards);
    Generator generate(seed + i);
    auto& changes = source.changes[names.back()];
    for (auto& document : generate.corpus(shape.documents)) changes.push_back(Change{document.id, document.version, std::move(document)});
    documents += changes.size();
    indexes.changed(names.back());
  }

  std::int64_t now_ms = 0;
  const auto indexing = Clock::now();
  const auto ticks = tick_until_committed(indexes, source, now_ms);
  const double index_seconds = seconds_since(indexing);

  std::size_t segments = 0;
  std::uint64_t bytes = 0;
  for (const auto& name : names) {
    const auto status = indexes.status(name);
    segments += status->segments;
    bytes += status->bytes;
  }

  Generator requests(seed ^ 0x9e3779b97f4a7c15u);
  std::vector<double> latencies;
  std::size_t refused = 0;
  for (std::size_t q = 0; q < shape.queries; ++q) {
    const auto request = requests.request(true);
    const auto start = Clock::now();
    try {
      indexes.search(names[q % names.size()], request);
    } catch (const std::invalid_argument&) {
      ++refused;  // a generated request the searcher refuses, as the reference does
    }
    latencies.push_back(seconds_since(start) * 1e6);
  }
  std::sort(latencies.begin(), latencies.end());
  const auto at = [&](double share) {
    return latencies[std::min(latencies.size() - 1, static_cast<std::size_t>(share * static_cast<double>(latencies.size())))];
  };

  std::printf("%s: %zu indexes, a corpus of %zu asked for each, %zu shards each\n", shape.label, shape.indexes, shape.documents, shape.shards);
  std::printf("  indexed %zu changes in %.3f s (%.0f per second), %zu ticks; %zu segments, %llu bytes\n", documents, index_seconds,
              static_cast<double>(documents) / index_seconds, ticks, segments, static_cast<unsigned long long>(bytes));
  std::printf("  %zu queries (%zu refused): p50 %.0f us, p99 %.0f us, max %.0f us\n", shape.queries, refused, at(0.50), at(0.99), latencies.back());
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 1;
  measure(Shape{"mail-shaped", 1000, 50, 1, 5000}, seed);
  measure(Shape{"one large index", 1, 50000, 4, 2000}, seed);
  return 0;
}
