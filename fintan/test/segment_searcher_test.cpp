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
#include <optional>
#include <random>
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
