//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/reference/reference_index.h"
#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"
#include "fintan/test/differential.h"

// Queries on one segment and across a shard's segments, differential against the reference index: seeded corpora over small vocabularies, so terms
// repeat, and generated requests; the same answer from both.

using fintan::reference::ReferenceIndex;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;
namespace query = fintan::query;

namespace {

using namespace fintan::test::differential;

// The segments searched, as the request takes them.
Searcher one(const Segment& segment, const std::vector<bool>& deleted) {
  return [&segment, deleted](const query::Request& request) { return fintan::segment::search(segment, deleted, request); };
}

Searcher many(const std::vector<Segment>& segments, const std::vector<std::vector<bool>>& deleted) {
  return [&segments, &deleted](const query::Request& request) {
    std::vector<fintan::segment::Part> parts;
    for (std::size_t i = 0; i < segments.size(); ++i) parts.push_back({segments[i], deleted[i]});
    return fintan::segment::search(parts, request);
  };
}

}  // namespace

TEST(SegmentSearcher, AnswersAsTheReferenceIndex) {
  Tally tally;
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    Generator generate(seed);
    const auto documents = generate.corpus(40);
    ReferenceIndex reference(schema());
    SegmentWriter writer(schema());
    for (const auto& document : documents) {
      reference.put(document);
      writer.add(document);
    }
    const Segment segment = Segment::open(writer.finish());
    for (int r = 0; r < 60; ++r)
      differ(tally, reference, one(segment, {}), generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 24 * 60 / 5) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}

TEST(SegmentSearcher, LeavesDeletedDocumentsOut) {
  Tally tally;
  for (std::uint64_t seed = 101; seed <= 116; ++seed) {
    Generator generate(seed);
    const auto documents = generate.corpus(40);
    ReferenceIndex reference(schema());
    SegmentWriter writer(schema());
    for (const auto& document : documents) writer.add(document);
    const Segment segment = Segment::open(writer.finish());
    std::vector<bool> deleted(segment.size());
    for (std::uint32_t d = 0; d < segment.size(); ++d) {
      deleted[d] = generate.chance(30);
      if (!deleted[d]) reference.put(documents[d]);
    }
    // The reference index forgets a removed document's statistics, the segment does not: all but scores agree.
    for (int r = 0; r < 60; ++r)
      differ(tally, reference, one(segment, deleted), generate.request(false), false, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 16 * 60 / 5) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}

// A corpus split across one to four segments, some with deletes: the shard's answer is the reference index's.
void across_segments(std::uint64_t first_seed, bool with_deletes) {
  Tally tally;
  for (std::uint64_t seed = first_seed; seed < first_seed + 16; ++seed) {
    Generator generate(seed);
    const auto documents = generate.corpus(40);
    const std::size_t count = 1 + seed % 4;
    ReferenceIndex reference(schema());
    std::vector<SegmentWriter> writers(count, SegmentWriter(schema()));
    std::vector<std::vector<const Document*>> held(count);
    for (std::size_t d = 0; d < documents.size(); ++d) {
      writers[d % count].add(documents[d]);
      held[d % count].push_back(&documents[d]);
    }
    std::vector<Segment> segments;
    std::vector<std::vector<bool>> deleted;
    for (std::size_t i = 0; i < count; ++i) {
      segments.push_back(Segment::open(writers[i].finish()));
      deleted.emplace_back(with_deletes ? segments.back().size() : 0);
    }
    for (std::size_t i = 0; i < count; ++i) {
      for (std::uint32_t n = 0; n < segments[i].size(); ++n) {
        if (with_deletes && generate.chance(30)) {
          deleted[i][n] = true;
          continue;
        }
        for (const auto* document : held[i])
          if (document->id == segments[i].id(n)) reference.put(*document);
      }
    }
    for (int r = 0; r < 60; ++r)
      differ(tally, reference, many(segments, deleted), generate.request(!with_deletes), !with_deletes,
             "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 16 * 60 / 5) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}

TEST(SegmentSearcher, AcrossSegmentsAnswersAsTheReferenceIndex) { across_segments(201, false); }

// The reference index forgets a removed document's statistics, the shard does not: all but scores agree.
TEST(SegmentSearcher, AcrossSegmentsLeavesDeletedDocumentsOut) { across_segments(301, true); }

// The segments searched in groups, as nodes each holding some of an index's shards search them: every group's statistics
// added, each group's share taken by the sums, the shares merged.
query::Results scattered(const std::vector<std::vector<fintan::segment::Part>>& groups, const query::Request& request) {
  fintan::segment::Statistics sums;
  for (const auto& group : groups) sums.add(fintan::segment::gather(group, request.query));
  std::vector<fintan::segment::Share> shares;
  for (const auto& group : groups) shares.push_back(fintan::segment::share(group, sums, request));
  return fintan::segment::merge(std::move(shares), request);
}

// Scores and sort values to the bit, so a page begun on one node goes on from another.
void expect_identical(const Answer& whole, const Answer& apart, const std::string& context) {
  expect_same(whole, apart, true, context);
  if (!whole.results || !apart.results || whole.results->hits.size() != apart.results->hits.size()) return;
  for (std::size_t i = 0; i < whole.results->hits.size(); ++i) {
    EXPECT_EQ(whole.results->hits[i].score, apart.results->hits[i].score) << context << " hit " << i;
    EXPECT_EQ(whole.results->hits[i].sort, apart.results->hits[i].sort) << context << " hit " << i;
  }
}

TEST(SegmentSearcher, ScatteredAnswersAsOneSearch) {
  int hits = 0, refused = 0;
  for (std::uint64_t seed = 401; seed <= 432; ++seed) {
    Generator generate(seed);
    const std::size_t count = 2 + seed % 5;
    std::vector<SegmentWriter> writers(count, SegmentWriter(schema()));
    for (const auto& document : generate.corpus(60)) writers[generate.below(count)].add(document);
    std::vector<Segment> segments;
    std::vector<std::vector<bool>> deleted;
    for (auto& writer : writers) {
      segments.push_back(Segment::open(writer.finish()));
      deleted.emplace_back(segments.back().size());
      for (std::size_t d = 0; d < segments.back().size(); ++d) deleted.back()[d] = generate.chance(seed % 2 ? 40 : 0);
    }
    // Some groups may hold no segment, as a shard not yet flushed.
    std::vector<fintan::segment::Part> whole;
    std::vector<std::vector<fintan::segment::Part>> groups(1 + seed % 4);
    for (std::size_t i = 0; i < count; ++i) {
      whole.push_back({segments[i], deleted[i]});
      groups[generate.below(groups.size())].push_back({segments[i], deleted[i]});
    }
    for (int r = 0; r < 60; ++r) {
      auto request = generate.request(true);
      const std::string context = "seed " + std::to_string(seed) + " request " + std::to_string(r);
      const Answer want = answer([&] { return fintan::segment::search(whole, request); });
      expect_identical(want, answer([&] { return scattered(groups, request); }), context);
      refused += want.results ? 0 : 1;
      if (!want.results || want.results->hits.empty()) continue;
      ++hits;
      const auto& middle = want.results->hits[want.results->hits.size() / 2];
      request.from = 0;
      request.search_after = query::Cursor{middle.sort, middle.id};
      expect_identical(answer([&] { return fintan::segment::search(whole, request); }), answer([&] { return scattered(groups, request); }),
                       context + " after " + middle.id);
    }
  }
  EXPECT_GT(hits, 32 * 60 / 5);
  EXPECT_GT(refused, 0);
}

// A prefix's term that only a deleted document holds in one group and a live one in the other: its frequency counts
// both, and the terms the prefix stands for are the whole index's first.
TEST(SegmentSearcher, CountsAPrefixsTermWhereOnlyDeletedDocumentsHoldIt) {
  const auto segment_of = [](const std::vector<std::pair<std::string, std::string>>& tags) {
    SegmentWriter writer(schema());
    for (const auto& [id, tag] : tags) writer.add(Document{id, 1, {{"tag", tag}}});
    return Segment::open(writer.finish());
  };
  const Segment left = segment_of({{"a", "pa"}, {"b", "pb"}, {"c", "pc"}});
  const Segment right = segment_of({{"d", "pa"}, {"e", "pb"}, {"f", "pd"}});
  const std::vector<bool> left_deleted{true, false, false}, right_deleted{false, true, false};
  query::Request request;
  request.query = {query::PhrasePrefix{"tag", "p", 2}};
  const auto there = fintan::segment::gather({{left, left_deleted}}, request.query);
  ASSERT_EQ(there.fields.size(), 1u);
  const auto& field = there.fields.begin()->second;
  EXPECT_EQ(field.totals.documents, 3u);
  EXPECT_EQ(field.frequencies, (std::map<std::string, std::uint64_t, std::less<>>{{"pa", 1}, {"pb", 1}, {"pc", 1}}));
  EXPECT_EQ(field.prefixes.at("p"), (std::set<std::string, std::less<>>{"pb", "pc"}));

  const auto whole = fintan::segment::search({{left, left_deleted}, {right, right_deleted}}, request);
  ASSERT_EQ(whole.total, 2u);  // b and d: pa and pb are the first two live
  expect_identical({whole, ""}, {scattered({{{left, left_deleted}}, {{right, right_deleted}}}, request), ""}, "prefix");
}

TEST(SegmentSearcher, RefusesStatisticsAndSharesNotTheRequests) {
  SegmentWriter writer(schema());
  writer.add(Document{"a", 1, {{"tag", std::string("x")}}});
  const Segment segment = Segment::open(writer.finish());
  const std::vector<bool> none;
  const std::vector<fintan::segment::Part> parts{{segment, none}};
  query::Request request;
  request.query = {query::Term{"tag", "x"}};
  EXPECT_THROW(fintan::segment::share(parts, {}, request), std::invalid_argument);
  EXPECT_THROW(fintan::segment::share(parts, fintan::segment::gather(parts, {query::Term{"tag", "y"}}), request), std::invalid_argument);
  auto wrong = fintan::segment::gather(parts, request.query);
  wrong.fields.begin()->second.frequencies["x"] = 2;  // past the field's one document
  EXPECT_THROW(fintan::segment::share(parts, wrong, request), std::invalid_argument);

  const auto share = fintan::segment::share(parts, fintan::segment::gather(parts, request.query), request);
  EXPECT_EQ(fintan::segment::merge({share}, request).total, 1u);
  auto sorted = request;
  sorted.sort = {{"size", true, false}, {"tag", true, false}};
  EXPECT_THROW(fintan::segment::merge({share}, sorted), std::invalid_argument);
  auto counted = request;
  counted.aggregations.push_back({"tags", query::TermsAggregation{"tag", 10}});
  EXPECT_THROW(fintan::segment::merge({share}, counted), std::invalid_argument);
}

TEST(SegmentSearcher, NoSegmentsAnswerNothing) {
  query::Request request;
  request.query = {query::Exists{"tag"}};
  request.aggregations.push_back({"tags", query::TermsAggregation{"tag", 10}});
  const auto results = fintan::segment::search(std::vector<fintan::segment::Part>{}, request);
  EXPECT_EQ(results.total, 0u);
  EXPECT_TRUE(results.hits.empty());
  ASSERT_EQ(results.aggregations.size(), 1u);
  request.from = query::kMaxResultWindow;
  request.size = 1;
  EXPECT_THROW(fintan::segment::search(std::vector<fintan::segment::Part>{}, request), std::invalid_argument);
}

TEST(SegmentSearcher, RefusesADeletedSetOfAnotherSize) {
  SegmentWriter writer(schema());
  writer.add(Document{"a", 1, {{"tag", std::string("x")}}});
  const Segment segment = Segment::open(writer.finish());
  query::Request request;
  request.query = {query::Exists{"tag"}};
  EXPECT_THROW(fintan::segment::search(segment, std::vector<bool>(2), request), std::invalid_argument);
  EXPECT_EQ(fintan::segment::search(segment, {true}, request).total, 0u);
  EXPECT_EQ(fintan::segment::search(segment, {false}, request).total, 1u);
}

TEST(SegmentSearcher, RefusesANaNBoundOrCursorValueAsTheReferenceIndexDoes) {
  // No number is NaN: a range's bound anywhere in the query, or a cursor's value, is refused before anything is read,
  // on every field, on one the index does not hold, and on an index of no segments, whole or in steps.
  const double nan = std::nan("");
  SegmentWriter writer(schema());
  ReferenceIndex reference(schema());
  const Document document{"a", 1, {{"n", std::int64_t{5}}, {"u", std::uint64_t{5}}, {"size", 5.0}, {"when", fintan::schema::Time{5}}}};
  writer.add(document);
  reference.put(document);
  const Segment segment = Segment::open(writer.finish());
  std::vector<query::Request> requests;
  for (const std::string field : {"n", "u", "size", "when", "nope"}) {
    query::Request lower;
    lower.query = {query::Range{field, query::Bound{nan, true}, {}}};
    requests.push_back(lower);
    query::Request nested;
    query::Bool node;
    node.should.push_back({query::MatchAll{}});
    node.must_not.push_back({query::Range{field, {}, query::Bound{nan, false}}});
    nested.query = {node};
    requests.push_back(nested);
    query::Request cursor;
    cursor.query = {query::MatchAll{}};
    cursor.sort = {{field, false, false}};
    cursor.search_after = query::Cursor{{nan}, "a"};
    requests.push_back(cursor);
  }
  for (std::size_t i = 0; i < requests.size(); ++i) {
    EXPECT_THROW(fintan::segment::search(segment, {false}, requests[i]), std::invalid_argument) << i;
    EXPECT_THROW(fintan::segment::search(std::vector<fintan::segment::Part>{}, requests[i]), std::invalid_argument) << i;
    EXPECT_THROW(reference.search(requests[i]), std::invalid_argument) << i;
    // A search taken in steps gathers first, and refuses a query's NaN there (a cursor's comes at the share).
    if (i % 3 == 2) continue;
    const std::vector<bool> none{false};
    EXPECT_THROW(fintan::segment::gather({{segment, none}}, requests[i].query), std::invalid_argument) << i;
    EXPECT_THROW(fintan::segment::gather({}, requests[i].query), std::invalid_argument) << i;
  }
}
