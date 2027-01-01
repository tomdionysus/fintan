//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdio>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "data/old_writer_efde4e2.h"
#include "fintan/query/query.h"
#include "fintan/query/search.h"
#include "fintan/schema/codec.h"
#include "fintan/schema/schema.h"
#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"

// Old data works: schemas and segments that the writer of commit efde4e2 made, before the wildcard field, as a store
// holds them (data/old_writer_efde4e2.h, written by data/make_old_writer_data.cpp against that build, never by hand).
// Today's reader opens them, and they answer every query as the same documents written today do.

namespace fintan::test {
namespace {

using schema::Document;
using schema::Field;
using schema::FieldType;
namespace query = fintan::query;

template <std::size_t N>
std::string bytes(const unsigned char (&data)[N]) {
  return std::string(reinterpret_cast<const char*>(data), N);
}

// The generator's schemas and documents, as it wrote them.
schema::Schema first_schema() {
  Field body{"body", FieldType::kText, true, {}, false};
  body.analyser.stemming = analysis::Stemming::kEnglish;
  return schema::Schema({body, Field{"tag", FieldType::kKeyword, true, {}, true}});
}

schema::Schema evolved_schema() {
  const auto first = first_schema();
  Field title{"title", FieldType::kText, false, {}, false};
  title.analyser.edge_ngrams = analysis::EdgeNgrams{2, 3};
  return first.evolve({first.fields()[0], first.fields()[1], title, Field{"code", FieldType::kKeyword, false, {}, false},
                       Field{"size", FieldType::kNumber, true, {}, false}, Field{"when", FieldType::kTime, false, {}, false}});
}

std::vector<Document> documents() {
  std::vector<Document> out;
  out.push_back({"a", 1, {{"body", std::string("the quick red fox runs")}, {"tag", std::string("x")}, {"size", 2.5}, {"when", schema::Time{3600000}}}});
  out.push_back({"b",
                 2,
                 {{"body", std::string("a dog")},
                  {"body", std::string("running dogs")},
                  {"title", std::string("Fox")},
                  {"tag", std::string("Y")},
                  {"tag", std::string("x")},
                  {"code", std::string("B")},
                  {"size", -1.0},
                  {"size", 7.0}}});
  out.push_back({"c", 1, {{"body", std::string("...")}, {"title", std::string("blue cat")}, {"when", schema::Time{-5}}}});
  out.push_back({"d", 3, {{"code", std::string("A")}, {"size", 0.0}}});
  return out;
}

std::string number(double value) {
  char out[32];
  std::snprintf(out, sizeof out, "%.17g", value);
  return out;
}

std::string sort_value(const query::SortValue& value) {
  if (const auto* text = std::get_if<std::string>(&value)) return "'" + *text + "'";
  if (const auto* figure = std::get_if<double>(&value)) return number(*figure);
  return "-";
}

// Every part of an answer, scores to the last bit.
std::string described(const query::Results& results) {
  std::string out = "total " + std::to_string(results.total) + ":";
  for (const auto& hit : results.hits) {
    out += " " + hit.id + "@" + number(hit.score);
    for (const auto& value : hit.sort) out += "/" + sort_value(value);
  }
  for (const auto& aggregation : results.aggregations) {
    out += " | " + aggregation.name + ":";
    if (const auto* buckets = std::get_if<std::vector<query::Bucket>>(&aggregation.value)) {
      for (const auto& bucket : *buckets) out += " " + sort_value(bucket.key) + "x" + std::to_string(bucket.count);
    } else {
      const auto& stats = std::get<query::Stats>(aggregation.value);
      out += " " + std::to_string(stats.count) + "," + number(stats.min) + "," + number(stats.max) + "," + number(stats.sum);
    }
  }
  return out;
}

query::Query of(auto node) { return query::Query{std::move(node)}; }

// A query of every kind over every field the old schema has, each with a sort and the aggregations.
std::vector<query::Request> requests() {
  const std::vector<query::Query> queries = {
      of(query::MatchAll{}),
      of(query::Term{"tag", "x"}),
      of(query::Term{"tag", "X", true}),
      of(query::Match{"body", "run dog"}),
      of(query::Phrase{"body", "red fox"}),
      of(query::PhrasePrefix{"body", "quick r", 10}),
      of(query::Match{"title", "fo"}),
      of(query::Prefix{"code", "A"}),
      of(query::Wildcard{"body", "d*g"}),
      of(query::Regexp{"body", "ru.*"}),
      of(query::Fuzzy{"body", "dgo", 1, 0, true}),
      of(query::Range{"size", query::Bound{0, true}, std::nullopt}),
      of(query::Range{"when", std::nullopt, query::Bound{0, false}}),
      of(query::Exists{"title"}),
      of(query::Ids{{"b", "d"}}),
      of(query::Bool{.must = {of(query::Exists{"body"})},
                     .filter = {},
                     .should = {of(query::Term{"tag", "y"})},
                     .must_not = {of(query::Term{"code", "A"})},
                     .minimum_should_match = {}}),
  };
  std::vector<query::Request> out;
  for (const auto& one : queries) {
    out.push_back(query::Request{one, {}, 0, 10, {}, {}, {}});
    out.push_back(query::Request{one,
                                 {{"code", false, true}, {"size", true, false}},
                                 0,
                                 10,
                                 {},
                                 {{"tags", query::TermsAggregation{"tag", 10}},
                                  {"sizes", query::StatsAggregation{"size"}},
                                  {"histogram", query::HistogramAggregation{"size", 4}},
                                  {"hours", query::DateHistogramAggregation{"when", 3600000}}},
                                 {}});
  }
  return out;
}

TEST(OldWriter, ItsSchemasAreReadAsTheyWere) {
  const auto first = schema::decode(bytes(old_writer::kFirstSchema));
  EXPECT_EQ(first, first_schema());
  EXPECT_EQ(first.version(), 1u);
  const auto evolved = schema::decode(bytes(old_writer::kEvolvedSchema));
  EXPECT_EQ(evolved, evolved_schema());
  EXPECT_EQ(evolved.version(), 2u);
  // Encoded again today, they are the same bytes: the codec has not moved for the old types.
  EXPECT_EQ(schema::encode(evolved), bytes(old_writer::kEvolvedSchema));
}

TEST(OldWriter, ItsSegmentsAnswerAsTheSameDocumentsWrittenToday) {
  segment::SegmentWriter writer(evolved_schema());
  for (const auto& document : documents()) writer.add(document);
  const auto today = segment::Segment::open(writer.finish());
  const auto old = segment::Segment::open(bytes(old_writer::kSegment));
  ASSERT_EQ(old.size(), 4u);
  EXPECT_EQ(old.schema_version(), 2u);
  for (std::uint32_t document = 0; document < old.size(); ++document) {
    EXPECT_EQ(old.id(document), today.id(document));
    EXPECT_EQ(old.version(document), today.version(document));
    EXPECT_EQ(old.stored(document), today.stored(document)) << old.id(document);
  }
  // Its stored values are the documents' own, as given, and not only what today's reader makes of today's writing.
  const std::set<std::string> kept = {"body", "tag", "size"};  // the fields the schema stores
  const auto given = documents();
  for (std::uint32_t document = 0; document < old.size(); ++document) {
    std::vector<std::pair<std::string, schema::Value>> expected;
    for (const auto& [field, value] : given.at(document).values)
      if (kept.count(field) != 0) expected.emplace_back(field, value);
    EXPECT_EQ(old.id(document), given.at(document).id);
    EXPECT_EQ(old.version(document), given.at(document).version);
    EXPECT_EQ(old.stored(document), expected) << old.id(document);
  }
  for (const auto& request : requests()) EXPECT_EQ(described(segment::search(old, {}, request)), described(segment::search(today, {}, request)));

  // The merged segment holds a, b and d (c was deleted before the merge), and answers as they do written whole.
  segment::SegmentWriter live(evolved_schema());
  for (const auto& document : documents())
    if (document.id != "c") live.add(document);
  const auto live_today = segment::Segment::open(live.finish());
  const auto merged = segment::Segment::open(bytes(old_writer::kMerged));
  ASSERT_EQ(merged.size(), 3u);
  EXPECT_FALSE(merged.find("c"));
  for (const auto& request : requests()) EXPECT_EQ(described(segment::search(merged, {}, request)), described(segment::search(live_today, {}, request)));

  // And a few answers outright, so the comparison is not of two wrong readers.
  EXPECT_EQ(described(segment::search(old, {}, query::Request{of(query::Term{"tag", "x"}), {}, 0, 10, {}, {}, {}})).substr(0, 8), "total 2:");
  EXPECT_EQ(segment::search(old, {}, query::Request{of(query::Range{"size", query::Bound{0, true}, std::nullopt}), {}, 0, 10, {}, {}, {}}).total, 3u);
  EXPECT_EQ(segment::search(old, {}, query::Request{of(query::Phrase{"body", "red fox"}), {}, 0, 10, {}, {}, {}}).hits.at(0).id, "a");
}

}  // namespace
}  // namespace fintan::test
