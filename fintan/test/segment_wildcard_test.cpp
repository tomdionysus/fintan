//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/reference/reference_index.h"
#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"
#include "fintan/test/differential.h"

// The wildcard field, as Elasticsearch 8's: a term, prefix, wildcard or regexp query matches a document's whole value,
// found by the value's trigrams and then checked, case-folded in ASCII on request; every match scores 1. Exact cases,
// then a differential against the reference index, which checks every value directly, across segments and merges.

using fintan::reference::ReferenceIndex;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;
namespace query = fintan::query;

namespace {

Schema code_schema() { return Schema({Field{"content", FieldType::kWildcard, true, {}, false}, Field{"path", FieldType::kKeyword, false, {}, false}}); }

Segment code_segment(const std::vector<Document>& documents) {
  SegmentWriter writer(code_schema());
  for (const auto& document : documents) writer.add(document);
  return Segment::open(writer.finish());
}

std::vector<Document> code() {
  return {Document{"a", 1, {{"content", std::string("int main() { return 0; }")}, {"path", std::string("src/main.cpp")}}},
          Document{"b", 1, {{"content", std::string("# README\nBuild with make.")}, {"path", std::string("README.md")}}},
          Document{"c", 1, {{"content", std::string("ab")}, {"path", std::string("ab")}}},
          Document{"d", 1, {{"content", std::string("first")}, {"content", std::string("Second MAIN")}}},
          Document{"e", 1, {{"path", std::string("empty")}}},
          Document{"f", 1, {{"content", std::string("bytes \xff\xfe then main")}}}};
}

std::set<std::string> ids(const Segment& segment, query::Query query) {
  query::Request request;
  request.query = std::move(query);
  request.size = 100;
  std::set<std::string> out;
  for (const auto& hit : fintan::segment::search(segment, {}, request).hits) {
    EXPECT_EQ(hit.score, 1) << hit.id;
    out.insert(hit.id);
  }
  return out;
}

using Ids = std::set<std::string>;

}  // namespace

TEST(SegmentWildcard, MatchesAWholeValueByItsTrigramsThenChecksIt) {
  const Segment segment = code_segment(code());
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "*main*"}}), (Ids{"a", "f"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "*main*", true}}), (Ids{"a", "d", "f"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "*ma?e*"}}), (Ids{"b"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "a?"}}), (Ids{"c"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "*"}}), (Ids{"a", "b", "c", "d", "f"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"content", "*\xff\xfe*"}}), (Ids{"f"}));
  EXPECT_EQ(ids(segment, {query::Term{"content", "ab"}}), (Ids{"c"}));
  EXPECT_EQ(ids(segment, {query::Term{"content", "AB"}}), (Ids{}));
  EXPECT_EQ(ids(segment, {query::Term{"content", "AB", true}}), (Ids{"c"}));
  EXPECT_EQ(ids(segment, {query::Term{"content", "main"}}), (Ids{}));
  EXPECT_EQ(ids(segment, {query::Prefix{"content", "# READ"}}), (Ids{"b"}));
  EXPECT_EQ(ids(segment, {query::Prefix{"content", "second", true}}), (Ids{"d"}));
  EXPECT_EQ(ids(segment, {query::Regexp{"content", ".*re(turn|ad).*"}}), (Ids{"a"}));
  EXPECT_EQ(ids(segment, {query::Regexp{"content", ".*re(turn|ad).*", true}}), (Ids{"a", "b"}));
  EXPECT_EQ(ids(segment, {query::Regexp{"content", "a."}}), (Ids{"c"}));
  EXPECT_EQ(ids(segment, {query::Exists{"content"}}), (Ids{"a", "b", "c", "d", "f"}));
}

// The cost, held without a clock: a leaf its trigrams prove reads no value, and any other reads only the documents its
// trigrams admit. One three-byte run between stars, its letters in either case, is proven: the trigrams are folded.
TEST(SegmentWildcard, ReadsNoValueWhenTheTrigramsProveTheMatch) {
  const Segment segment = code_segment(code());
  const auto checked = [&](query::Query query, const Ids& expected) {
    query::Request request;
    request.query = std::move(query);
    request.size = 100;
    fintan::segment::Work work;
    Ids found;
    for (const auto& hit : fintan::segment::search(segment, {}, request, &work).hits) found.insert(hit.id);
    EXPECT_EQ(found, expected);
    return work.documents_checked;
  };
  EXPECT_EQ(checked({query::Wildcard{"content", "*mai*", true}}, {"a", "d", "f"}), 0u);
  EXPECT_EQ(checked({query::Wildcard{"content", "*"}}, {"a", "b", "c", "d", "f"}), 0u);
  EXPECT_EQ(checked({query::Wildcard{"content", "*) {*"}}, {"a"}), 0u);  // no letter: either case is the same
  // Case-sensitive letters are not proven (the folded trigram admits MAI too), nor is a longer run: the three its
  // trigrams admit, of six, are read.
  EXPECT_EQ(checked({query::Wildcard{"content", "*mai*"}}, {"a", "f"}), 3u);
  EXPECT_EQ(checked({query::Wildcard{"content", "*main*", true}}, {"a", "d", "f"}), 3u);
}

TEST(SegmentWildcard, TakesCaseInsensitiveOnAKeywordFieldToo) {
  const Segment segment = code_segment(code());
  EXPECT_EQ(ids(segment, {query::Term{"path", "readme.MD", true}}), (Ids{"b"}));
  EXPECT_EQ(ids(segment, {query::Prefix{"path", "SRC/", true}}), (Ids{"a"}));
  EXPECT_EQ(ids(segment, {query::Wildcard{"path", "*.CPP", true}}), (Ids{"a"}));
  EXPECT_EQ(ids(segment, {query::Regexp{"path", "readme\\..*", true}}), (Ids{"b"}));
  EXPECT_EQ(ids(segment, {query::Regexp{"path", "readme\\..*"}}), (Ids{}));
}

TEST(SegmentWildcard, RefusesSortAggregationAndOtherQueries) {
  const Segment segment = code_segment(code());
  query::Request sorted;
  sorted.sort.push_back({"content", true, false});
  EXPECT_THROW(fintan::segment::search(segment, {}, sorted), std::invalid_argument);
  query::Request counted;
  counted.aggregations.push_back({"a", query::TermsAggregation{"content", 5}});
  EXPECT_THROW(fintan::segment::search(segment, {}, counted), std::invalid_argument);
  query::Request matched;
  matched.query = {query::Match{"content", "main"}};
  EXPECT_THROW(fintan::segment::search(segment, {}, matched), std::invalid_argument);
}

TEST(SegmentWildcard, AMergeKeepsWhatItFinds) {
  const auto documents = code();
  SegmentWriter first(code_schema()), second(code_schema());
  for (std::size_t d = 0; d < documents.size(); ++d) (d % 2 ? first : second).add(documents[d]);
  const Segment a = Segment::open(first.finish()), b = Segment::open(second.finish());
  const Segment merged = Segment::open(fintan::segment::merge(code_schema(), {{&a, {}}, {&b, {}}}));
  EXPECT_EQ(merged.size(), documents.size());
  EXPECT_EQ(ids(merged, {query::Wildcard{"content", "*main*", true}}), (Ids{"a", "d", "f"}));
  EXPECT_EQ(ids(merged, {query::Exists{"content"}}), (Ids{"a", "b", "c", "d", "f"}));
}

namespace {

using fintan::test::differential::differ;
using fintan::test::differential::Tally;

// Values over a few bytes, cases and a non-UTF-8 byte, so trigrams repeat and folding matters.
class Values {
 public:
  explicit Values(std::uint64_t seed) : _random(seed) {}

  std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(_random); }

  std::string value(std::size_t most) {
    static const std::vector<std::string> kPieces = {"a", "b", "A", "B", "ab", "ba", ".", "/", "\xff", "\xc3\xa9", "main", "MAIN"};
    std::string out;
    for (std::size_t n = below(most + 1); n > 0; --n) out += kPieces[below(kPieces.size())];
    return out;
  }

  std::vector<Document> corpus(std::size_t most) {
    std::vector<Document> out;
    for (std::size_t i = 0; i < most; ++i) {
      Document document{"d" + std::to_string(100 + i), 1, {}};
      for (std::size_t n = below(3); n > 0; --n) document.values.emplace_back("content", value(6));
      if (below(2)) document.values.emplace_back("path", value(3));
      out.push_back(std::move(document));
    }
    return out;
  }

  query::Query leaf() {
    static const std::vector<std::string> kFields = {"content", "content", "path"};
    static const std::vector<std::string> kWildcards = {"*ab*", "*a?b*", "a*", "*b", "?", "*", "*main*", "*\xff*", "*.?/*", "ab*ba", "*aba*", "*\xc3\xa9*"};
    static const std::vector<std::string> kRegexps = {".*ab.*", "a.*", "(ab|ba)+", ".*[ab]{3}.*", ".*main.*", "[^a]*", ".*\xc3\xa9.*", "a?b?", ".*"};
    const std::string& field = kFields[below(kFields.size())];
    const bool fold = below(2);
    switch (below(5)) {
      case 0:
        return {query::Term{field, value(3), fold}};
      case 1:
        return {query::Prefix{field, value(2), fold}};
      case 2:
        return {query::Wildcard{field, kWildcards[below(kWildcards.size())], fold}};
      case 3:
        return {query::Regexp{field, kRegexps[below(kRegexps.size())], fold}};
      default:
        return {query::Exists{field}};
    }
  }

  query::Request request() {
    query::Request out;
    if (below(3) == 0) {
      query::Bool node;
      node.must.push_back(leaf());
      node.should.push_back(leaf());
      if (below(2)) node.must_not.push_back(leaf());
      out.query = {node};
    } else {
      out.query = leaf();
    }
    out.sort.push_back({below(8) == 0 ? "content" : "", true, false});
    out.size = 100;
    return out;
  }

 private:
  std::mt19937_64 _random;
};

}  // namespace

TEST(SegmentWildcard, AnswersAsTheReferenceIndexAcrossSegmentsAndMerges) {
  Tally tally;
  const std::vector<bool> none;
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    Values values(seed);
    const auto documents = values.corpus(40);
    ReferenceIndex reference(code_schema());
    const std::size_t count = 1 + seed % 3;
    std::vector<SegmentWriter> writers(count, SegmentWriter(code_schema()));
    for (std::size_t d = 0; d < documents.size(); ++d) {
      reference.put(documents[d]);
      writers[d % count].add(documents[d]);
    }
    std::vector<Segment> segments;
    for (auto& writer : writers) segments.push_back(Segment::open(writer.finish()));
    std::vector<fintan::segment::MergeSource> sources;
    for (const auto& segment : segments) sources.push_back({&segment, {}});
    const Segment merged = Segment::open(fintan::segment::merge(code_schema(), sources));
    for (int r = 0; r < 60; ++r) {
      const auto request = values.request();
      const std::string context = "seed " + std::to_string(seed) + " request " + std::to_string(r);
      differ(
          tally, reference,
          [&](const query::Request& asked) {
            std::vector<fintan::segment::Part> parts;
            for (const auto& segment : segments) parts.push_back({segment, none});
            return fintan::segment::search(parts, asked);
          },
          request, true, context + " apart");
      differ(tally, reference, [&](const query::Request& asked) { return fintan::segment::search(merged, {}, asked); }, request, true, context + " merged");
    }
  }
  EXPECT_GT(tally.hits, 24 * 60 / 2) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}
