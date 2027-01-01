//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dagda/test/fixtures/cluster.h"
#include "fintan/index/indexes.h"
#include "fintan/index/source.h"
#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"
#include "fintan/store/dagda_store.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/generator.h"
#include "server/document_store.h"
#include "server/mapping.h"
#include "server/merge.h"
#include "server/search.h"

// Measured, not asserted (design 7): the index service over Dagda on three in-process nodes, written on one and searched
// on another, the same shapes as tools/fintan_measure's at a smaller size. Disabled, as no gate uses its figures; run it
// with --gtest_also_run_disabled_tests --gtest_filter=MeasureDagda.*. Figures in docs/measurements.md.

using fintan::index::Change;
using fintan::index::Changes;
using fintan::index::Indexes;
using fintan::index::IndexesBounds;
using fintan::test::differential::Generator;
namespace store = fintan::store;

namespace {

// The background that runs a merge at once, within the call that starts it.
fintan::test::InlineBackground at_once;

using Clock = std::chrono::steady_clock;

constexpr auto kDeadline = std::chrono::milliseconds(10000);
constexpr auto kSettle = std::chrono::seconds(300);
constexpr std::size_t kExtent = 16u << 20;
constexpr auto kAbsence = std::chrono::milliseconds(500);

dagda::heads::SpaceId open_space(dagda::test::ClusterNode& node) {
  const auto opened = node.api().registers().open("fintan/registers", dagda::Context::Registers::defaults(), kDeadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  return opened.space;
}

// The ports on one node.
struct On {
  explicit On(dagda::test::ClusterNode& node)
      : objects(node.api(), kDeadline, kExtent, node.context().time().executor()),
        registers(node.api(), open_space(node), kDeadline, node.context().time().executor()),
        leases(node.api(), "fintan", kDeadline, kAbsence) {}
  store::DagdaObjects objects;
  store::DagdaRegisters registers;
  store::DagdaLeases leases;
};

// The ports of a node, each call counted and timed, to say where a tick's time goes.
class Timed final : public store::Objects, public store::Registers, public store::Leases {
 public:
  struct Spent {
    std::size_t calls = 0;
    double seconds = 0;
  };

  explicit Timed(On& on) : _on(on) {}

  // Defined ahead of its callers, as its return type is deduced.
  template <typename Call>
  auto time(const char* name, Call call) {
    const auto start = std::chrono::steady_clock::now();
    auto out = call();
    auto& spent = _spent[name];
    spent.calls += 1;
    spent.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return out;
  }

  std::string put(std::string_view bytes) override {
    return time("objects.put", [&] { return _on.objects.put(bytes); });
  }
  std::optional<std::string> get(std::string_view id) override {
    return time("objects.get", [&] { return _on.objects.get(id); });
  }
  std::vector<std::optional<std::string>> get_many(const std::vector<std::string_view>& ids) override {
    return time("objects.get_many", [&] { return _on.objects.get_many(ids); });
  }
  std::size_t max_bytes() const override { return _on.objects.max_bytes(); }
  void commit(std::vector<store::RegisterOp> ops) override {
    time("registers.commit", [&] {
      _on.registers.commit(std::move(ops));
      return 0;
    });
  }
  std::optional<std::string> read(std::string_view key) override {
    return time("registers.read", [&] { return _on.registers.read(key); });
  }
  std::vector<std::pair<std::string, std::string>> list(std::string_view prefix) override {
    return time("registers.list", [&] { return _on.registers.list(prefix); });
  }
  std::vector<std::vector<std::pair<std::string, std::string>>> list_many(const std::vector<std::string>& prefixes) override {
    return time("registers.list_many", [&] { return _on.registers.list_many(prefixes); });
  }
  std::size_t watch(std::function<void()> notice) override { return _on.registers.watch(std::move(notice)); }
  void unwatch(std::size_t token) override { _on.registers.unwatch(token); }
  fintan::store::Acquired acquire(std::string_view name) override {
    return time("leases.acquire", [&] { return _on.leases.acquire(name); });
  }
  bool stands(std::string_view name, const fintan::index::WriterLease& mine) override {
    return time("leases.stands", [&] { return _on.leases.stands(name, mine); });
  }
  void release(std::string_view name, const fintan::index::WriterLease& mine) override {
    time("leases.release", [&] {
      _on.leases.release(name, mine);
      return 0;
    });
  }

  void clear() { _spent.clear(); }

  void print() const {
    for (const auto& [name, spent] : _spent)
      std::printf("    %-17s %7zu calls, %9.3f s, %8.0f us each\n", name.c_str(), spent.calls, spent.seconds,
                  spent.seconds * 1e6 / static_cast<double>(spent.calls));
  }

 private:
  On& _on;
  std::map<std::string, Spent> _spent;
};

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

// Whether every shard of every index is at the end of its stream, as this node sees it.
bool all_committed(Indexes& indexes, const MemorySource& source) {
  for (const auto& [name, changes] : source.changes) {
    std::optional<std::vector<std::string>> cursors;
    try {
      cursors = indexes.committed(name);
    } catch (const store::Unavailable&) {
      return false;
    }
    if (!cursors) return false;
    for (const auto& cursor : *cursors)
      if (cursor != std::to_string(changes.size())) return false;
  }
  return true;
}

struct Shape {
  const char* label;
  std::size_t indexes;
  std::size_t documents;  // asked of the generator, per index
  std::size_t shards;     // per index
  std::size_t queries;
};

void measure(const Shape& shape, std::uint64_t seed) {
  dagda::test::Cluster cluster;
  for (const auto* name : {"a", "b", "c"}) cluster.add(name);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  On a(cluster[0]), b(cluster[1]);
  MemorySource source, none;
  IndexesBounds bounds;
  bounds.readers = std::max<std::size_t>(shape.indexes, 1);
  Timed timed(a);
  Indexes writing(timed, timed, timed, at_once, source, bounds);
  Indexes reading(b.objects, b.registers, b.leases, at_once, none, bounds);

  std::vector<std::string> names;
  std::size_t documents = 0;
  for (std::size_t i = 0; i < shape.indexes; ++i) {
    names.push_back("idx" + std::to_string(i));
    ASSERT_TRUE(writing.create(names.back(), fintan::test::differential::schema(), shape.shards));
    Generator generate(seed + i);
    auto& changes = source.changes[names.back()];
    for (auto& document : generate.corpus(shape.documents)) changes.push_back(Change{document.id, document.version, std::move(document)});
    documents += changes.size();
    writing.changed(names.back());
  }

  std::int64_t now_ms = 0;
  std::size_t ticks = 0;
  const auto indexing = Clock::now();
  while (!all_committed(writing, source)) {
    writing.tick(now_ms);
    now_ms += 1000;
    ++ticks;
    ASSERT_LT(seconds_since(indexing), std::chrono::duration<double>(kSettle).count()) << "not committed in time";
  }
  const double index_seconds = seconds_since(indexing);
  const auto converging = Clock::now();
  ASSERT_TRUE(dagda::test::wait_until([&] { return all_committed(reading, source); }, kSettle)) << "b never saw every commit";
  const double converge_seconds = seconds_since(converging);

  std::size_t segments = 0;
  std::uint64_t bytes = 0;
  for (const auto& name : names) {
    const auto status = writing.status(name);
    ASSERT_TRUE(status);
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
      reading.search(names[q % names.size()], request);
    } catch (const std::invalid_argument&) {
      ++refused;  // a generated request the searcher refuses, as the reference does
    }
    latencies.push_back(seconds_since(start) * 1e6);
  }
  std::sort(latencies.begin(), latencies.end());
  const auto at = [&](double share) {
    return latencies[std::min(latencies.size() - 1, static_cast<std::size_t>(share * static_cast<double>(latencies.size())))];
  };

  std::printf("%s over Dagda: %zu indexes, a corpus of %zu asked for each, %zu shards each\n", shape.label, shape.indexes, shape.documents, shape.shards);
  std::printf("  indexed on a: %zu changes in %.3f s (%.0f per second), %zu ticks; %zu segments, %llu bytes\n", documents, index_seconds,
              static_cast<double>(documents) / index_seconds, ticks, segments, static_cast<unsigned long long>(bytes));
  timed.print();
  std::printf("  b saw every commit %.3f s later\n", converge_seconds);
  std::printf("  %zu queries on b (%zu refused): p50 %.0f us, p99 %.0f us, max %.0f us\n", shape.queries, refused, at(0.50), at(0.99), latencies.back());
}

// A search's hit fetch, as the server makes it (design 9: a hit's source is read from the document store, the truth):
// the code-search host's shape, files of about 36 KB, written on a and fetched on b, each store call timed.
void measure_hits(std::size_t hits, std::size_t nodes) {
  const auto count = nodes;
  dagda::test::Cluster cluster;
  for (const auto* name : {"a", "b", "c"}) {
    if (nodes == 0) break;
    cluster.add(name);
    --nodes;
  }
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  On a(cluster[0]);
  std::optional<On> other;  // one node is both the writer and the reader
  On& b = count > 1 ? other.emplace(cluster[count - 1]) : a;
  const auto decode = [](std::string_view, std::string_view) { return fintan::schema::Document{}; };
  const auto changed = [](std::string_view) {};
  fintan::server::DocumentStore writer(a.objects, a.registers, a.leases, decode, changed);
  Timed timed(b);
  fintan::server::DocumentStore fetching(timed, timed, timed, decode, changed);
  fintan::server::DocumentStore waiting(b.objects, b.registers, b.leases, decode, changed);

  std::vector<std::string> ids, sources;
  for (std::size_t at = 0; at < hits; ++at) {
    ids.push_back("src/file" + std::to_string(at) + ".c");
    std::string text = R"({"path": ")" + ids.back() + R"(", "blob": "0123456789abcdef0123456789abcdef01234567", "content": ")";
    while (text.size() < 36000) text += "int function_" + std::to_string(at) + "_" + std::to_string(text.size()) + "(void) { return 0; }\\n";
    sources.push_back(text + R"("})");
  }
  std::vector<fintan::server::Edit> edits;
  for (std::size_t at = 0; at < hits; ++at) edits.push_back({.id = ids[at], .source = sources[at], .expect = {}});
  for (const auto& attempt : writer.write("code", edits)) ASSERT_FALSE(attempt.failed);
  ASSERT_TRUE(dagda::test::wait_until([&] { return waiting.get("code", ids.back()).has_value(); }, kSettle)) << "b never saw the writes";

  const auto report = [&](const char* how, Clock::time_point start, std::size_t bytes) {
    const double seconds = seconds_since(start);
    std::printf("hit fetch over Dagda, %s: %zu hits of about 36 KB on b, %zu bytes, %.3f s, %.0f us a hit\n", how, hits, bytes, seconds,
                seconds * 1e6 / static_cast<double>(hits));
    timed.print();
    timed.clear();
  };
  auto start = Clock::now();
  std::size_t bytes = 0;
  for (const auto& id : ids) {
    const auto got = fetching.get("code", id);
    ASSERT_TRUE(got) << id;
    bytes += got->source.size();
  }
  report("one by one", start, bytes);

  // In pages, as a search reply asks: Elasticsearch's default size, then the whole window at once.
  for (const std::size_t size : {std::size_t{10}, hits}) {
    start = Clock::now();
    bytes = 0;
    for (std::size_t from = 0; from < hits; from += size) {
      std::vector<std::pair<std::string, std::string>> page;
      for (std::size_t at = from; at < std::min(hits, from + size); ++at) page.emplace_back("code", ids[at]);
      for (const auto& got : fetching.get_many(page)) {
        ASSERT_TRUE(got);
        bytes += got->source.size();
      }
    }
    const auto how = "in pages of " + std::to_string(size);
    report(how.c_str(), start, bytes);
  }

  // The whole reply, as the code-search host asks it: one page, sorted by path, _source its path and blob alone.
  const auto mapping = fintan::server::parse_mapping(
      *dannan::json::parse(R"({"properties": {"path": {"type": "keyword"}, "blob": {"type": "keyword"}, "content": {"type": "wildcard"}}})"));
  const auto body = *dannan::json::parse(R"({"size": 1000, "sort": [{"path": "asc"}], "_source": ["path", "blob"]})");
  fintan::query::Results results;
  results.total = hits;
  for (const auto& id : ids) results.hits.push_back({.id = id, .score = 0, .sort = {fintan::query::SortValue{id}}});
  const std::vector<fintan::server::SearchedIndex> parts{{.index = "code", .search = fintan::server::parse_search(body, mapping), .results = results}};
  double fetching_seconds = 0;
  const auto fetch = [&](const std::vector<std::pair<std::string, std::string>>& page) {
    const auto begun = Clock::now();
    auto out = fetching.get_many(page);
    fetching_seconds += seconds_since(begun);
    return out;
  };
  start = Clock::now();
  const auto reply = fintan::server::search_reply(parts, fintan::server::merge_results(parts, 0, 1000), fetch, {}, {});
  const auto made = seconds_since(start);
  start = Clock::now();
  const auto answer = dannan::json::to_bytes(dannan::json::value(reply));
  const auto written = seconds_since(start);
  std::printf("the reply, one page of %zu sorted, _source [path, blob]: %.3f s made (%.3f s of it the fetch), %.3f s written, %zu bytes, %.0f us a hit\n", hits,
              made, fetching_seconds, written, answer.size(), (made + written) * 1e6 / static_cast<double>(hits));
  timed.print();
  timed.clear();

  // Ceiling 4, as the code-search host now asks it: _source false and docvalue_fields [path, blob], the values from the
  // segment's columns for the page alone, and the store asked nothing. Timed against the same search without fields.
  fintan::segment::SegmentWriter built(fintan::schema::Schema({fintan::schema::Field{"path", fintan::schema::FieldType::kKeyword, false, {}, false},
                                                               fintan::schema::Field{"blob", fintan::schema::FieldType::kKeyword, false, {}, false},
                                                               fintan::schema::Field{"content", fintan::schema::FieldType::kWildcard, true, {}, false}}));
  for (std::size_t at = 0; at < hits; ++at)
    built.add(fintan::schema::Document{
        ids[at], 1, {{"path", ids[at]}, {"blob", std::string("0123456789abcdef0123456789abcdef01234567")}, {"content", sources[at].substr(0, 36000)}}});
  const auto segment = fintan::segment::Segment::open(built.finish());
  std::size_t asked = 0;
  const auto none = [&](const std::vector<std::pair<std::string, std::string>>& page) {
    asked += page.size();
    return std::vector<std::optional<fintan::server::Stored>>(page.size());
  };
  for (const auto* given : {R"({"size": 1000, "sort": [{"path": "asc"}], "_source": false})",
                            R"({"size": 1000, "sort": [{"path": "asc"}], "_source": false, "docvalue_fields": ["path", "blob"]})"}) {
    const auto search = fintan::server::parse_search(*dannan::json::parse(given), mapping);
    double best = 1e9;
    std::size_t size = 0;
    for (int run = 0; run < 20; ++run) {
      start = Clock::now();
      fintan::segment::Work work;
      const std::vector<fintan::server::SearchedIndex> one{
          {.index = "code", .search = search, .results = fintan::segment::search(segment, {}, search.request, &work)}};
      const auto made_one = fintan::server::search_reply(one, fintan::server::merge_results(one, 0, 1000), none, {}, {});
      size = dannan::json::to_bytes(dannan::json::value(made_one)).size();
      best = std::min(best, seconds_since(start));
    }
    std::printf("the reply from the segment, %s: best of 20 %.3f ms, %zu bytes, %.1f us a hit, the store asked for %zu\n", given, best * 1e3, size,
                best * 1e6 / static_cast<double>(hits), asked);
  }
  EXPECT_EQ(asked, 0u);
}

// The first search after a start (the code-search host: took 161-221 ms, then 2-4): an index of code-shaped files
// written on a, then a search on b from a fresh Indexes, as a started server has, against the searches after it, each
// store call timed. Measure only: where the first call's time goes.
void measure_first_search(std::size_t files) {
  dagda::test::Cluster cluster;
  for (const auto* name : {"a", "b", "c"}) cluster.add(name);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  On a(cluster[0]), b(cluster[1]);
  MemorySource source, none;
  const IndexesBounds bounds;
  Indexes writing(a.objects, a.registers, a.leases, at_once, source, bounds);
  const fintan::schema::Schema code({fintan::schema::Field{"path", fintan::schema::FieldType::kKeyword, false, {}, false},
                                     fintan::schema::Field{"blob", fintan::schema::FieldType::kKeyword, false, {}, false},
                                     fintan::schema::Field{"content", fintan::schema::FieldType::kWildcard, true, {}, false}});
  ASSERT_TRUE(writing.create("code", code, 1));
  auto& changes = source.changes["code"];
  std::size_t bytes = 0;
  for (std::size_t at = 0; at < files; ++at) {
    const auto path = "src/dir" + std::to_string(at % 20) + "/file" + std::to_string(at) + ".cpp";
    std::string text;
    while (text.size() < 4000 + (at * 7919) % 18000)
      text += "int function_" + std::to_string(at) + "_" + std::to_string(text.size()) + "(void) { return 0; }\n";
    bytes += text.size();
    changes.push_back(
        Change{path, 1, fintan::schema::Document{path, 1, {{"path", path}, {"blob", std::string(40, 'a' + static_cast<char>(at % 26))}, {"content", text}}}});
  }
  writing.changed("code");
  std::int64_t now_ms = 0;
  const auto indexing = Clock::now();
  while (!all_committed(writing, source)) {
    writing.tick(now_ms);
    now_ms += 1000;
    ASSERT_LT(seconds_since(indexing), std::chrono::duration<double>(kSettle).count()) << "not committed in time";
  }
  const auto status = writing.status("code");
  ASSERT_TRUE(status);
  std::printf("the first search: %zu files, %zu bytes of content, %zu segments, %llu bytes indexed\n", files, bytes, status->segments,
              static_cast<unsigned long long>(status->bytes));
  {
    Indexes seeing(b.objects, b.registers, b.leases, at_once, none, bounds);
    ASSERT_TRUE(dagda::test::wait_until([&] { return all_committed(seeing, source); }, kSettle)) << "b never saw the commits";
  }

  // The code-search host's narrowed grep: a wildcard on the content, its path and blob, sorted by path.
  fintan::query::Request request{.query = {fintan::query::Wildcard{"content", "*function_17_4*", false}},
                                 .sort = {fintan::query::SortKey{"path", true, false}},
                                 .from = 0,
                                 .size = 1000,
                                 .search_after = std::nullopt,
                                 .aggregations = {},
                                 .fields = {"path", "blob"}};
  for (int start = 1; start <= 2; ++start) {
    Timed timed(b);
    Indexes reading(timed, timed, timed, at_once, none, bounds);
    for (int call = 1; call <= 6; ++call) {
      const auto begun = Clock::now();
      const auto found = reading.search("code", request);
      const double took = seconds_since(begun);
      ASSERT_TRUE(found);
      std::printf("  start %d, search %d: %.3f ms, %zu hits\n", start, call, took * 1e3, found->hits.size());
      if (call == 1 || call == 2) {
        timed.print();
      }
      timed.clear();
    }
  }
}

// Segment::open alone, each stage timed as it ends (LDC on 4c1576e): a segment of code-shaped files as the first search
// met, and one ten times larger, one run each, to see whether the decode is linear in the segment.
void measure_open(std::size_t files) {
  fintan::segment::SegmentWriter built(fintan::schema::Schema({fintan::schema::Field{"path", fintan::schema::FieldType::kKeyword, false, {}, false},
                                                               fintan::schema::Field{"blob", fintan::schema::FieldType::kKeyword, false, {}, false},
                                                               fintan::schema::Field{"content", fintan::schema::FieldType::kWildcard, true, {}, false}}));
  for (std::size_t at = 0; at < files; ++at) {
    const auto path = "src/dir" + std::to_string(at % 20) + "/file" + std::to_string(at) + ".cpp";
    std::string text;
    while (text.size() < 4000 + (at * 7919) % 18000)
      text += "int function_" + std::to_string(at) + "_" + std::to_string(text.size()) + "(void) { return 0; }\n";
    built.add(fintan::schema::Document{path, 1, {{"path", path}, {"blob", std::string(40, 'a' + static_cast<char>(at % 26))}, {"content", text}}});
  }
  auto bytes = built.finish();
  const auto size = bytes.size();
  std::vector<std::pair<std::string, double>> stages;
  auto last = Clock::now();
  const auto begun = last;
  const auto segment = fintan::segment::Segment::open(std::move(bytes), [&](std::string_view stage) {
    const auto now = Clock::now();
    stages.emplace_back(std::string(stage), std::chrono::duration<double>(now - last).count());
    last = now;
  });
  const double whole = seconds_since(begun);
  std::printf("Segment::open, %zu files, %zu bytes, %zu documents: %.1f ms, %.1f ms a MB\n", files, size, segment.size(), whole * 1e3,
              whole * 1e3 / (static_cast<double>(size) / 1e6));
  for (const auto& [stage, seconds] : stages) std::printf("    %-10s %8.1f ms  %4.0f%%\n", stage.c_str(), seconds * 1e3, 100 * seconds / whole);
}

}  // namespace

TEST(MeasureDagda, DISABLED_SegmentOpen) {
  measure_open(400);
  measure_open(4000);
}

TEST(MeasureDagda, DISABLED_FirstSearch) { measure_first_search(400); }

TEST(MeasureDagda, DISABLED_HitFetch) {
  std::printf("three nodes, fetched on the third:\n");
  measure_hits(171, 3);
  std::printf("one node, as the code-search host runs:\n");
  measure_hits(171, 1);
}

TEST(MeasureDagda, DISABLED_ManySmallIndexes) { measure(Shape{"mail-shaped", 200, 50, 1, 2000}, 1); }

TEST(MeasureDagda, DISABLED_OneLargeIndex) { measure(Shape{"one large index", 1, 20000, 4, 1000}, 1); }
