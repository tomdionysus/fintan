//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// fintan_measure: index and query rates and latency, measured, not asserted (design 7). Its own composition root: it
// wires the index service over the in-memory store and a source of generated corpora, and names the steady clock.
// Three shapes: many small indexes, as a mail host has; one large index in several shards; and whole source files in a
// wildcard field, as a code-search host has, each search beside the plain scan of every file it must beat.
//
//   fintan_measure [seed]         every shape
//   fintan_measure [seed] code    the code-shaped one alone

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/index/indexes.h"
#include "fintan/index/source.h"
#include "fintan/schema/schema.h"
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

// A source file of about `bytes`: lines drawn from a fixed set, some with a number of their own, and the rare line once
// when asked.
std::string code_file(std::uint64_t& state, std::size_t bytes, bool rare) {
  static const char* const kLines[] = {
      "  return std::move(value);\n",
      "  for (std::size_t i = 0; i < count; ++i) {\n",
      "  if (!found) continue;\n",
      "  const auto& entry = table.at(key);\n",
      "  items.erase(std::remove_if(items.begin(), items.end(), gone), items.end());\n",
      "  std::vector<std::string> names;\n",
      "  throw std::invalid_argument(\"unexpected \" + name);\n",
      "}\n\n",
      "  // The caller keeps the buffer until the reply is written.\n",
      "  while (cursor != end && *cursor != '\\n') ++cursor;\n",
      "  out.push_back(static_cast<char>(byte & 0xFF));\n",
      "  EXPECT_EQ(result.size(), expected.size());\n",
      "#include <algorithm>\n",
      "  auto lock = std::unique_lock(_mutex);\n",
      "  switch (state) {\n    case State::kOpen:\n      break;\n  }\n",
      "  return status == Status::kDone ? total : 0;\n",
  };
  const auto next = [&] {
    state = state * 6364136223846793005u + 1442695040888963407u;
    return static_cast<std::size_t>(state >> 33);
  };
  std::string out;
  while (out.size() < bytes) {
    const std::size_t pick = next() % (std::size(kLines) + 4);
    if (pick < std::size(kLines)) {
      out += kLines[pick];
    } else {
      out += "  int v" + std::to_string(next() % 100000) + " = compute_" + std::to_string(next() % 1000) + "(" + std::to_string(next() % 100) + ");\n";
    }
    if (rare && out.size() >= bytes / 2) {
      out += "  quorum_lease_renewal(term);\n";
      rare = false;
    }
  }
  return out;
}

// One `*abc*` leaf for each trigram of the phrase, every one required: how a code-search host asks for a run of text.
fintan::query::Query leaves(std::string_view phrase, bool case_insensitive) {
  fintan::query::Bool all;
  std::set<std::string> seen;
  for (std::size_t i = 0; i + 2 < phrase.size(); ++i) {
    std::string pattern = "*";
    for (const char c : phrase.substr(i, 3)) {
      if (c == '*' || c == '?' || c == '\\') pattern += '\\';
      pattern += c;
    }
    pattern += '*';
    if (seen.insert(pattern).second) all.must.push_back({fintan::query::Wildcard{"content", pattern, case_insensitive}});
  }
  return {std::move(all)};
}

std::string escaped(std::string_view phrase) {
  std::string out;
  for (const char c : phrase) {
    if (c == '*' || c == '?' || c == '\\') out += '\\';
    out += c;
  }
  return out;
}

void measure_code(std::size_t files, std::size_t bytes_each, std::uint64_t seed) {
  using fintan::schema::Field;
  using fintan::schema::FieldType;
  fintan::test::FakeCluster cluster;
  fintan::test::FakeNode node(cluster, "n1");
  MemorySource source;
  IndexesBounds bounds;
  fintan::test::InlineBackground at_once;
  Indexes indexes(node, node, node, at_once, source, bounds);
  const std::string name = "code";
  indexes.create(name, fintan::schema::Schema({Field{"content", FieldType::kWildcard, true, {}, false}, Field{"path", FieldType::kKeyword, false, {}, false}}),
                 1);

  std::vector<std::string> contents;
  std::uint64_t state = seed;
  std::size_t total_bytes = 0;
  auto& changes = source.changes[name];
  for (std::size_t i = 0; i < files; ++i) {
    contents.push_back(code_file(state, bytes_each, i % 50 == 7));
    total_bytes += contents.back().size();
    const std::string id = "src/file" + std::to_string(i) + ".cpp";
    changes.push_back(Change{id, 1, fintan::schema::Document{id, 1, {{"content", contents.back()}, {"path", id}}}});
  }
  indexes.changed(name);
  std::int64_t now_ms = 0;
  const auto indexing = Clock::now();
  const auto ticks = tick_until_committed(indexes, source, now_ms);
  const double index_seconds = seconds_since(indexing);
  const auto status = indexes.status(name);

  std::printf("code-shaped: %zu files, %zu bytes of content, one shard\n", files, total_bytes);
  std::printf("  indexed in %.3f s (%.1f files, %.0f KB per second), %zu ticks; %zu segments, %llu bytes\n", index_seconds,
              static_cast<double>(files) / index_seconds, static_cast<double>(total_bytes) / 1024 / index_seconds, ticks, status->segments,
              static_cast<unsigned long long>(status->bytes));

  // The median of five runs, in milliseconds.
  const auto median = [](const auto& run) {
    std::vector<double> times;
    for (int i = 0; i < 5; ++i) {
      const auto start = Clock::now();
      run();
      times.push_back(seconds_since(start) * 1e3);
    }
    std::sort(times.begin(), times.end());
    return times[2];
  };
  const auto scan = [&](std::string_view phrase) {
    std::size_t holding = 0;
    const double ms = median([&] {
      holding = 0;
      for (const auto& content : contents) holding += content.find(phrase) != std::string::npos ? 1 : 0;
    });
    std::printf("  %-58s %5zu files  %9.3f ms\n", ("scan of every file for \"" + std::string(phrase) + "\"").c_str(), holding, ms);
  };
  const auto search = [&](const char* label, fintan::query::Query query, std::size_t size) {
    fintan::query::Request request;
    request.query = std::move(query);
    request.size = size;
    std::size_t total = 0;
    const double ms = median([&] { total = indexes.search(name, request)->total; });
    std::printf("  %-58s %5zu files  %9.3f ms\n", label, total, ms);
  };
  const std::string common = "return std::move(value);", rare = "quorum_lease_renewal(term);", absent = "std::move_if(";
  using fintan::query::Wildcard;
  scan(common);
  scan(rare);
  scan(absent);
  search("match_all, no hits asked", {fintan::query::MatchAll{}}, 0);
  search("one leaf *std*, either case, no hits asked", {Wildcard{"content", "*std*", true}}, 0);
  search("one leaf *std*, either case, 10 hits", {Wildcard{"content", "*std*", true}}, 10);
  search("one leaf *quo*, either case", {Wildcard{"content", "*quo*", true}}, 0);
  search("one leaf *std*, this case (checked)", {Wildcard{"content", "*std*", false}}, 0);
  search("a leaf for each trigram of the common phrase, either case", leaves(common, true), 0);
  search("a leaf for each trigram of the rare phrase, either case", leaves(rare, true), 0);
  search("a leaf for each trigram of the absent phrase, either case", leaves(absent, true), 0);
  search("the common phrase between stars, either case", {Wildcard{"content", "*" + escaped(common) + "*", true}}, 0);
  search("the common phrase between stars, this case", {Wildcard{"content", "*" + escaped(common) + "*", false}}, 0);
  search("the rare phrase between stars, either case", {Wildcard{"content", "*" + escaped(rare) + "*", true}}, 0);
  search("the absent phrase between stars, either case", {Wildcard{"content", "*" + escaped(absent) + "*", true}}, 0);
  search("the absent phrase between stars, this case", {Wildcard{"content", "*" + escaped(absent) + "*", false}}, 0);
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 1;
  if (argc > 2 && std::string_view(argv[2]) == "code") {
    measure_code(400, 36000, seed);
    return 0;
  }
  measure(Shape{"mail-shaped", 1000, 50, 1, 5000}, seed);
  measure(Shape{"one large index", 1, 50000, 4, 2000}, seed);
  measure_code(400, 36000, seed);
  return 0;
}
