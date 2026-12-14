//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "fintan/reference/reference_index.h"

// The reference index's aggregations: terms, histogram, date histogram and stats, over every match.

using fintan::query::Aggregation;
using fintan::query::Bool;
using fintan::query::DateHistogramAggregation;
using fintan::query::HistogramAggregation;
using fintan::query::Query;
using fintan::query::Request;
using fintan::query::SortValue;
using fintan::query::StatsAggregation;
using fintan::query::Term;
using fintan::query::TermsAggregation;
using fintan::reference::Bucket;
using fintan::reference::ReferenceIndex;
using fintan::reference::Results;
using fintan::reference::Stats;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;

namespace {

Field field(std::string name, FieldType type) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  return out;
}

// a: size 30, tag Beta, sent 3000; b: size 10, tag alpha; c: sizes 20 and 40, tag gamma; d: no size, tag alpha;
// e: size 10 twice, no tag.
ReferenceIndex sample() {
  Field tag = field("tag", FieldType::kKeyword);
  tag.fold_keyword = true;
  ReferenceIndex index(Schema({field("body", FieldType::kText), tag, field("size", FieldType::kNumber), field("sent", FieldType::kTime)}));
  index.put(Document{"a", 1, {{"size", 30.0}, {"tag", std::string("Beta")}, {"sent", Time{3000}}}});
  index.put(Document{"b", 1, {{"size", 10.0}, {"tag", std::string("alpha")}}});
  index.put(Document{"c", 1, {{"size", 20.0}, {"size", 40.0}, {"tag", std::string("gamma")}}});
  index.put(Document{"d", 1, {{"tag", std::string("alpha")}}});
  index.put(Document{"e", 1, {{"size", 10.0}, {"size", 10.0}}});
  return index;
}

// The one aggregation's result for a request matching every document, or with the query given.
Results aggregate(const ReferenceIndex& index, Aggregation aggregation, Query query = Query{Bool{}}) {
  Request request;
  request.query = std::move(query);
  request.size = 0;
  request.aggregations = {std::move(aggregation)};
  return index.search(request);
}

std::vector<Bucket> buckets(const Results& results) {
  if (results.aggregations.size() != 1 || !std::holds_alternative<std::vector<Bucket>>(results.aggregations[0].value)) return {};
  return std::get<std::vector<Bucket>>(results.aggregations[0].value);
}

Stats stats(const Results& results) {
  if (results.aggregations.size() != 1 || !std::holds_alternative<Stats>(results.aggregations[0].value)) return Stats{99, 0, 0, 0, 0};
  return std::get<Stats>(results.aggregations[0].value);
}

std::vector<std::pair<SortValue, std::size_t>> pairs(const std::vector<Bucket>& in) {
  std::vector<std::pair<SortValue, std::size_t>> out;
  for (const auto& bucket : in) out.emplace_back(bucket.key, bucket.count);
  return out;
}

using Pairs = std::vector<std::pair<SortValue, std::size_t>>;

}  // namespace

TEST(ReferenceIndexAggregation, TermsAreTheMostHeldFirstThenByValue) {
  const ReferenceIndex index = sample();
  const auto results = aggregate(index, Aggregation{"tags", TermsAggregation{"tag", 2}});
  ASSERT_EQ(results.aggregations.size(), 1u);
  EXPECT_EQ(results.aggregations[0].name, "tags");
  EXPECT_TRUE(results.hits.empty());  // size 0: aggregations still see every match
  EXPECT_EQ(pairs(buckets(results)), (Pairs{{std::string("alpha"), 2}, {std::string("beta"), 1}}));
  // A document counts once per distinct value.
  EXPECT_EQ(pairs(buckets(aggregate(index, Aggregation{"sizes", TermsAggregation{"size", 10}}))), (Pairs{{10.0, 2}, {20.0, 1}, {30.0, 1}, {40.0, 1}}));
  EXPECT_TRUE(buckets(aggregate(index, Aggregation{"none", TermsAggregation{"nowhere", 10}})).empty());
}

TEST(ReferenceIndexAggregation, AHistogramKeysEachValueByItsIntervalAndKeepsEmptyBuckets) {
  const ReferenceIndex index = sample();
  EXPECT_EQ(pairs(buckets(aggregate(index, Aggregation{"h", HistogramAggregation{"size", 15}}))), (Pairs{{0.0, 2}, {15.0, 1}, {30.0, 2}}));
  EXPECT_EQ(pairs(buckets(aggregate(index, Aggregation{"h", HistogramAggregation{"size", 5}}))),
            (Pairs{{10.0, 2}, {15.0, 0}, {20.0, 1}, {25.0, 0}, {30.0, 1}, {35.0, 0}, {40.0, 1}}));
  EXPECT_EQ(pairs(buckets(aggregate(index, Aggregation{"d", DateHistogramAggregation{"sent", 1000}}))), (Pairs{{3000.0, 1}}));
  EXPECT_TRUE(buckets(aggregate(index, Aggregation{"h", HistogramAggregation{"size", 5}}, Query{Term{"tag", "nothing"}})).empty());
}

TEST(ReferenceIndexAggregation, StatsSummariseTheMatchingValues) {
  const ReferenceIndex index = sample();
  const Stats all = stats(aggregate(index, Aggregation{"s", StatsAggregation{"size"}}));
  EXPECT_EQ(all.count, 6u);  // every value: a 30, b 10, c 20 and 40, e 10 and 10
  EXPECT_EQ(all.min, 10.0);
  EXPECT_EQ(all.max, 40.0);
  EXPECT_EQ(all.sum, 120.0);
  EXPECT_EQ(all.avg, 20.0);
  const Stats alpha = stats(aggregate(index, Aggregation{"s", StatsAggregation{"size"}}, Query{Term{"tag", "alpha"}}));
  EXPECT_EQ(alpha.count, 1u);
  EXPECT_EQ(alpha.sum, 10.0);
  const Stats none = stats(aggregate(index, Aggregation{"s", StatsAggregation{"size"}}, Query{Term{"tag", "nothing"}}));
  EXPECT_EQ(none.count, 0u);
  EXPECT_EQ(none.avg, 0.0);
}

TEST(ReferenceIndexAggregation, AggregationsAreBounded) {
  const ReferenceIndex index = sample();
  for (const Aggregation& aggregation :
       {Aggregation{"x", TermsAggregation{"body", 10}}, Aggregation{"x", TermsAggregation{"tag", fintan::query::kMaxBuckets + 1}},
        Aggregation{"x", HistogramAggregation{"tag", 1}}, Aggregation{"x", HistogramAggregation{"size", 0}}, Aggregation{"x", HistogramAggregation{"size", -1}},
        Aggregation{"x", HistogramAggregation{"size", 0.0001}}, Aggregation{"x", DateHistogramAggregation{"sent", 0}},
        Aggregation{"x", DateHistogramAggregation{"size", 1000}}, Aggregation{"x", StatsAggregation{"tag"}}}) {
    EXPECT_THROW(aggregate(index, aggregation), std::invalid_argument);
  }
  EXPECT_NO_THROW(aggregate(index, Aggregation{"x", HistogramAggregation{"size", 0.001}}));  // 30,001 buckets
}
