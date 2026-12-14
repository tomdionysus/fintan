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

Schema schema() {
  Field body{"body", FieldType::kText, true, {}, false};
  body.analyser.stemming = fintan::analysis::Stemming::kEnglish;
  Field title{"title", FieldType::kText, false, {}, false};
  title.analyser.edge_ngrams = fintan::analysis::EdgeNgrams{2, 4};
  return Schema({body, title, Field{"tag", FieldType::kKeyword, false, {}, true}, Field{"code", FieldType::kKeyword, false, {}, false},
                 Field{"size", FieldType::kNumber, false, {}, false}, Field{"when", FieldType::kTime, false, {}, false}});
}

const std::vector<std::string> kWords = {"red", "fox", "dog", "the", "run", "runs", "running", "blue", "cat", "Fox", "quick", "jump"};
const std::vector<std::string> kTags = {"x", "y", "Y", "z", "w"};
const std::vector<std::string> kCodes = {"A", "b", "B"};

class Generator {
 public:
  explicit Generator(std::uint64_t seed) : _random(seed) {}

  std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(_random); }
  bool chance(int percent) { return below(100) < static_cast<std::size_t>(percent); }
  template <typename T>
  const T& pick(const std::vector<T>& from) {
    return from[below(from.size())];
  }

  std::string words(std::size_t most) {
    std::string out;
    const std::size_t n = below(most + 1);
    for (std::size_t i = 0; i < n; ++i) out += (i ? " " : "") + pick(kWords);
    return out;
  }
  double number() { return static_cast<double>(below(27)) / 2 - 3; }
  std::int64_t time() { return static_cast<std::int64_t>(below(12)) * 3600000 + static_cast<std::int64_t>(below(3)); }

  std::vector<Document> corpus(std::size_t most) {
    std::vector<Document> out;
    for (std::size_t i = 0; i < most; ++i) {
      if (chance(20)) continue;
      char id[8];
      std::snprintf(id, sizeof id, "d%02zu", i);
      Document document{id, 1, {}};
      auto& values = document.values;
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("body", chance(10) ? std::string("...") : words(8));
      if (chance(60)) values.emplace_back("title", words(4));
      for (std::size_t n = below(4); n > 0; --n) values.emplace_back("tag", pick(kTags));
      if (chance(50)) values.emplace_back("code", pick(kCodes));
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("size", number());
      if (chance(60)) values.emplace_back("when", fintan::schema::Time{time()});
      out.push_back(std::move(document));
    }
    return out;
  }

  query::Query leaf() {
    static const std::vector<std::string> text = {"body", "title", "tag", "code", "nope"};
    switch (below(12)) {
      case 0:
        return {query::Term{pick(text), chance(50) ? pick(kWords) : pick(kTags)}};
      case 1:
        return {query::Match{pick(text), words(3)}};
      case 2:
        return {query::Phrase{pick(text), words(3)}};
      case 3:
        return {query::Prefix{pick(text), pick(std::vector<std::string>{"", "r", "ru", "f", "Y", "b", "fo"})}};
      case 4:
        return {query::Wildcard{pick(text), pick(std::vector<std::string>{"f*", "*o*", "r?d", "*", "?"})}};
      case 5:
        return {query::Regexp{pick(text), pick(std::vector<std::string>{"f.x", "[a-c].*", "ru.*", "y|z"})}};
      case 6:
        return {query::Fuzzy{pick(text), pick(std::vector<std::string>{"fx", "rinning", "dgo", "Y", "jmup"}), static_cast<unsigned>(below(3)), below(2),
                             chance(50)}};
      case 7: {
        query::Range range{pick(std::vector<std::string>{"size", "when", "nope"}), {}, {}};
        const bool time = range.field == "when";
        if (chance(70)) range.lower = query::Bound{time ? static_cast<double>(this->time()) : number(), chance(50)};
        if (chance(70)) range.upper = query::Bound{time ? static_cast<double>(this->time()) : number(), chance(50)};
        return {range};
      }
      case 8:
        return {query::Exists{pick(std::vector<std::string>{"body", "title", "tag", "code", "size", "when", "nope"})}};
      case 9: {
        query::Ids ids;
        for (std::size_t n = below(4); n > 0; --n) ids.values.push_back("d" + std::to_string(10 + below(30)));
        return {ids};
      }
      default:
        return {query::Match{"body", words(2)}};
    }
  }

  query::Query any(int depth) {
    if (depth == 0 || chance(55)) return leaf();
    query::Bool node;
    for (std::size_t n = below(3); n > 0; --n) node.must.push_back(any(depth - 1));
    for (std::size_t n = below(2); n > 0; --n) node.filter.push_back(any(depth - 1));
    for (std::size_t n = below(4); n > 0; --n) node.should.push_back(any(depth - 1));
    for (std::size_t n = below(2); n > 0; --n) node.must_not.push_back(any(depth - 1));
    if (chance(25)) node.minimum_should_match = below(3);
    return {node};
  }

  // A request; with scores false, none of its order rests on a score.
  query::Request request(bool scores) {
    query::Request out;
    out.query = any(2);
    static const std::vector<std::string> keys = {"", "size", "when", "tag", "code", "nope"};
    for (std::size_t n = scores ? below(3) : 1 + below(2); n > 0; --n) {
      std::string field = pick(keys);
      if (!scores && field.empty()) field = "size";
      out.sort.push_back({field, chance(50), chance(30)});
    }
    out.from = below(6);
    out.size = below(12);
    for (std::size_t n = below(3); n > 0; --n) {
      query::Aggregation aggregation;
      aggregation.name = "a" + std::to_string(n);
      switch (below(4)) {
        case 0:
          aggregation.kind = query::TermsAggregation{pick(std::vector<std::string>{"tag", "code", "size", "when", "nope"}), 1 + below(5)};
          break;
        case 1:
          aggregation.kind = query::HistogramAggregation{pick(std::vector<std::string>{"size", "when"}), chance(50) ? 2.5 : 1};
          break;
        case 2:
          aggregation.kind = query::DateHistogramAggregation{"when", 3600000};
          break;
        default:
          aggregation.kind = query::StatsAggregation{pick(std::vector<std::string>{"size", "when", "nope"})};
      }
      out.aggregations.push_back(std::move(aggregation));
    }
    return out;
  }

 private:
  std::mt19937_64 _random;
};

// An answer, or the refusal: both must give the same.
struct Answer {
  std::optional<query::Results> results;
  std::string error;
};

template <typename Search>
Answer answer(Search search) {
  try {
    return {search(), ""};
  } catch (const std::invalid_argument& error) {
    return {std::nullopt, error.what()};
  }
}

bool close(double a, double b) { return a == b || std::fabs(a - b) <= 1e-9 * std::max(std::fabs(a), std::fabs(b)); }

void expect_same(const Answer& want, const Answer& got, bool scores, const std::string& context) {
  ASSERT_EQ(want.results.has_value(), got.results.has_value()) << context << ": " << want.error << " / " << got.error;
  if (!want.results) {
    EXPECT_EQ(want.error, got.error) << context;
    return;
  }
  const auto& a = *want.results;
  const auto& b = *got.results;
  EXPECT_EQ(a.total, b.total) << context;
  ASSERT_EQ(a.hits.size(), b.hits.size()) << context;
  for (std::size_t i = 0; i < a.hits.size(); ++i) {
    EXPECT_EQ(a.hits[i].id, b.hits[i].id) << context << " hit " << i;
    ASSERT_EQ(a.hits[i].sort.size(), b.hits[i].sort.size()) << context;
    if (scores) EXPECT_TRUE(close(a.hits[i].score, b.hits[i].score)) << context << " hit " << i << ": " << a.hits[i].score << " / " << b.hits[i].score;
    for (std::size_t k = 0; k < a.hits[i].sort.size(); ++k) {
      const auto* x = std::get_if<double>(&a.hits[i].sort[k]);
      const auto* y = std::get_if<double>(&b.hits[i].sort[k]);
      if (x && y)
        EXPECT_TRUE(close(*x, *y)) << context << " hit " << i << " key " << k;
      else
        EXPECT_EQ(a.hits[i].sort[k], b.hits[i].sort[k]) << context << " hit " << i << " key " << k;
    }
  }
  ASSERT_EQ(a.aggregations.size(), b.aggregations.size()) << context;
  for (std::size_t i = 0; i < a.aggregations.size(); ++i) {
    EXPECT_EQ(a.aggregations[i].name, b.aggregations[i].name) << context;
    if (const auto* x = std::get_if<std::vector<query::Bucket>>(&a.aggregations[i].value)) {
      const auto& y = std::get<std::vector<query::Bucket>>(b.aggregations[i].value);
      ASSERT_EQ(x->size(), y.size()) << context << " aggregation " << i;
      for (std::size_t j = 0; j < x->size(); ++j) {
        EXPECT_EQ((*x)[j].key, y[j].key) << context << " aggregation " << i << " bucket " << j;
        EXPECT_EQ((*x)[j].count, y[j].count) << context << " aggregation " << i << " bucket " << j;
      }
    } else {
      const auto& s = std::get<query::Stats>(a.aggregations[i].value);
      const auto& t = std::get<query::Stats>(b.aggregations[i].value);
      EXPECT_EQ(s.count, t.count) << context;
      EXPECT_EQ(s.min, t.min) << context;
      EXPECT_EQ(s.max, t.max) << context;
      EXPECT_EQ(s.sum, t.sum) << context;
      EXPECT_EQ(s.avg, t.avg) << context;
    }
  }
}

// How many requests gave hits, and how many were refused, so a gate that compares nothing fails.
struct Tally {
  int hits = 0;
  int refused = 0;
};

// Each request, then the page after the middle hit of its answer, from both.
// The segments searched, as the request takes them.
using Searcher = std::function<query::Results(const query::Request&)>;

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

void differ(Tally& tally, const ReferenceIndex& reference, const Searcher& search, query::Request request, bool scores, const std::string& context) {
  const Answer want = answer([&] { return reference.search(request); });
  const Answer got = answer([&] { return search(request); });
  expect_same(want, got, scores, context);
  tally.refused += want.results ? 0 : 1;
  tally.hits += want.results && !want.results->hits.empty() ? 1 : 0;
  if (!want.results || want.results->hits.empty() || !got.results || got.results->hits.empty()) return;
  const auto& middle = want.results->hits[want.results->hits.size() / 2];
  request.from = 0;
  request.search_after = query::Cursor{middle.sort, middle.id};
  expect_same(answer([&] { return reference.search(request); }), answer([&] { return search(request); }), scores, context + " after " + middle.id);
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
