//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <climits>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "fintan/query/query.h"
#include "fintan/query/search.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

// Seeded corpora over small vocabularies (so terms repeat), their schema, and generated requests: the differential
// gates' input, and the measurement tool's. Needs no GoogleTest.

namespace fintan::test::differential {

using schema::Document;
using schema::Field;
using schema::FieldType;
using schema::Schema;

inline Schema schema() {
  Field body{"body", FieldType::kText, true, {}, false};
  body.analyser.stemming = fintan::analysis::Stemming::kEnglish;
  Field title{"title", FieldType::kText, false, {}, false};
  title.analyser.edge_ngrams = fintan::analysis::EdgeNgrams{2, 4};
  return Schema({body, title, Field{"tag", FieldType::kKeyword, false, {}, true}, Field{"code", FieldType::kKeyword, false, {}, false},
                 Field{"size", FieldType::kNumber, false, {}, false}, Field{"when", FieldType::kTime, false, {}, false},
                 Field{"n", FieldType::kLong, false, {}, false}, Field{"u", FieldType::kUnsignedLong, false, {}, false}});
}

inline const std::vector<std::string> kWords = {"red", "fox", "dog", "the", "run", "runs", "running", "blue", "cat", "Fox", "quick", "jump"};
inline const std::vector<std::string> kTags = {"x", "y", "Y", "z", "w"};
inline const std::vector<std::string> kCodes = {"A", "b", "B"};
// Whole numbers at the ends of their types and either side of 2^53, where a double no longer holds every one.
inline const std::vector<std::int64_t> kLongs = {
    INT64_MIN, INT64_MIN + 1, -(std::int64_t{1} << 53) - 1, -1, 0, 1, std::int64_t{1} << 53, (std::int64_t{1} << 53) + 1, INT64_MAX - 1, INT64_MAX};
inline const std::vector<std::uint64_t> kUnsignedLongs = {
    0, 1, std::uint64_t{1} << 53, (std::uint64_t{1} << 53) + 1, (std::uint64_t{1} << 63) - 1, std::uint64_t{1} << 63, UINT64_MAX - 1, UINT64_MAX};
// A range's bound on them: each kind of number, fractions, and the doubles 2^53, 2^63 and 2^64.
inline const std::vector<query::Number> kWholeBounds = {query::Number{std::int64_t{0}},
                                                        query::Number{INT64_MIN},
                                                        query::Number{INT64_MAX},
                                                        query::Number{std::int64_t{1} << 53},
                                                        query::Number{(std::uint64_t{1} << 53) + 1},
                                                        query::Number{std::uint64_t{1} << 63},
                                                        query::Number{UINT64_MAX},
                                                        query::Number{-0.5},
                                                        query::Number{0.5},
                                                        query::Number{9007199254740992.0},
                                                        query::Number{9223372036854775808.0},
                                                        query::Number{-9223372036854775808.0},
                                                        query::Number{18446744073709551616.0}};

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
      char id[24];  // "d" and a size_t, which GCC counts at its widest
      std::snprintf(id, sizeof id, "d%02zu", i);
      Document document{id, 1, {}};
      auto& values = document.values;
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("body", chance(10) ? std::string("...") : words(8));
      if (chance(60)) values.emplace_back("title", words(4));
      for (std::size_t n = below(4); n > 0; --n) values.emplace_back("tag", pick(kTags));
      if (chance(50)) values.emplace_back("code", pick(kCodes));
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("size", number());
      if (chance(60)) values.emplace_back("when", fintan::schema::Time{time()});
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("n", pick(kLongs));
      for (std::size_t n = below(3); n > 0; --n) values.emplace_back("u", pick(kUnsignedLongs));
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
        query::Range range{pick(std::vector<std::string>{"size", "when", "nope", "n", "u"}), {}, {}};
        const bool time = range.field == "when", whole = range.field == "n" || range.field == "u";
        const auto bound = [&] { return whole ? pick(kWholeBounds) : query::Number{time ? static_cast<double>(this->time()) : number()}; };
        if (chance(70)) range.lower = query::Bound{bound(), chance(50)};
        if (chance(70)) range.upper = query::Bound{bound(), chance(50)};
        return {range};
      }
      case 8:
        return {query::Exists{pick(std::vector<std::string>{"body", "title", "tag", "code", "size", "when", "nope", "n", "u"})}};
      case 9: {
        query::Ids ids;
        for (std::size_t n = below(4); n > 0; --n) ids.values.push_back("d" + std::to_string(10 + below(30)));
        // No ids stands for every document, so the random stream is the one drawn before MatchAll came.
        if (ids.values.empty()) return {query::MatchAll{}};
        return {ids};
      }
      case 10:
        return {query::PhrasePrefix{pick(text), words(2) + " " + pick(std::vector<std::string>{"r", "f", "Y", "b", "fo", "x"}), 1 + below(3)}};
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
    static const std::vector<std::string> keys = {"", "size", "when", "tag", "code", "nope", "n", "u"};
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
          aggregation.kind = query::TermsAggregation{pick(std::vector<std::string>{"tag", "code", "size", "when", "nope", "n", "u"}), 1 + below(5)};
          break;
        case 1:
          if (chance(50)) {
            aggregation.kind = query::HistogramAggregation{pick(std::vector<std::string>{"size", "when"}), chance(50) ? 2.5 : 1};
          } else {
            // A long's values run from -2^63 to 2^64: 2^61 keeps a span of them countable, 2^40 often not, and the
            // refusal (past query::kMaxBuckets buckets) is compared as the answer is.
            aggregation.kind = query::HistogramAggregation{pick(std::vector<std::string>{"n", "u"}), chance(80) ? 0x1p61 : 0x1p40};
          }
          break;
        case 2:
          aggregation.kind = query::DateHistogramAggregation{"when", 3600000};
          break;
        default:
          aggregation.kind = query::StatsAggregation{pick(std::vector<std::string>{"size", "when", "nope", "n", "u"})};
      }
      out.aggregations.push_back(std::move(aggregation));
    }
    return out;
  }

 private:
  std::mt19937_64 _random;
};

}  // namespace fintan::test::differential
