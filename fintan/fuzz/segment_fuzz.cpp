//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The segment reader (fintan/segment/segment.h): bytes from a store, untrusted. Segment::open may throw only
// FormatError; a segment it opens then answers every question its API takes without failing, and searches over it
// (fintan/segment/searcher.h) throw at most std::invalid_argument, a request refused. Two targets: the bytes as given,
// which reach the framing and the checksum, and the bytes sealed with a footer computed for them, which reach every
// section's checks past the checksum.

#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dannan/fuzz/fuzz.h"
#include "fintan/query/search.h"
#include "fintan/segment/encoding.h"
#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"

namespace fintan::fuzz {
namespace {

using dannan::fuzz::Registration;
using dannan::net::Bytes;
using schema::Document;
using schema::Field;
using schema::FieldType;
using segment::FormatError;
using segment::Segment;
namespace query = fintan::query;

// The footer's last part: the CRC-32C of every byte before it, then the magic. A sealed input is the segment without it.
constexpr std::size_t kSeal = 8;

// ---- Seeds ------------------------------------------------------------------------------------------------------

schema::Schema sample_schema() {
  Field body{"body", FieldType::kText, true, {}, false};
  body.analyser.stemming = analysis::Stemming::kEnglish;
  Field title{"title", FieldType::kText, false, {}, false};
  title.analyser.edge_ngrams = analysis::EdgeNgrams{2, 3};
  return schema::Schema({body, title, Field{"tag", FieldType::kKeyword, false, {}, true}, Field{"code", FieldType::kKeyword, false, {}, false},
                         Field{"size", FieldType::kNumber, false, {}, false}, Field{"when", FieldType::kTime, false, {}, false},
                         Field{"path", FieldType::kWildcard, true, {}, false}, Field{"n", FieldType::kLong, false, {}, false},
                         Field{"u", FieldType::kUnsignedLong, false, {}, false}});
}

std::vector<Document> sample_documents() {
  std::vector<Document> out;
  out.push_back({"a",
                 1,
                 {{"body", std::string("the quick red fox runs")},
                  {"tag", std::string("x")},
                  {"path", std::string("src/Main.c")},
                  {"size", 2.5},
                  {"when", schema::Time{3600000}},
                  {"n", std::numeric_limits<std::int64_t>::min()},
                  {"n", std::int64_t{9007199254740993}},
                  {"u", std::numeric_limits<std::uint64_t>::max()}}});
  out.push_back({"b",
                 2,
                 {{"body", std::string("a dog")},
                  {"body", std::string("running dogs")},
                  {"title", std::string("Fox")},
                  {"tag", std::string("Y")},
                  {"tag", std::string("x")},
                  {"code", std::string("B")},
                  {"path", std::string("a")},
                  {"path", std::string("docs/read me.md")},
                  {"size", -1.0},
                  {"size", 7.0}}});
  out.push_back({"c", 1, {{"body", std::string("...")}, {"title", std::string("blue cat")}, {"when", schema::Time{-5}}}});
  out.push_back({"d",
                 3,
                 {{"code", std::string("A")},
                  {"size", 0.0},
                  {"n", std::numeric_limits<std::int64_t>::max()},
                  {"u", std::uint64_t{0}},
                  {"u", std::uint64_t{9007199254740993}}}});
  return out;
}

Bytes as_bytes(std::string_view text) { return Bytes(text.begin(), text.end()); }

// Segments of every shape the writer gives: none, one document, and the sample's several fields of every type.
std::vector<std::string> sample_segments() {
  std::vector<std::string> out;
  out.push_back(segment::SegmentWriter(sample_schema()).finish());
  segment::SegmentWriter one(schema::Schema({Field{"body", FieldType::kText, false, {}, false}}));
  one.add({"only", 1, {{"body", std::string("one two two")}}});
  out.push_back(one.finish());
  segment::SegmentWriter several(sample_schema());
  for (const auto& document : sample_documents()) several.add(document);
  out.push_back(several.finish());
  return out;
}

// ---- Exercise ---------------------------------------------------------------------------------------------------

void try_search(const Segment& opened, const std::vector<bool>& deleted, const query::Request& request) {
  try {
    const auto results = segment::search(opened, deleted, request);
    if (!results.hits.empty() && request.aggregations.empty()) {
      auto next = request;
      next.from = 0;
      next.search_after = query::Cursor{results.hits.back().sort, results.hits.back().id};
      (void)segment::search(opened, deleted, next);
    }
  } catch (const std::invalid_argument&) {
  }
}

// Every question the API takes, of every field and document, then a search of each kind over each field.
void exercise(const Segment& opened) {
  const auto& fields = opened.fields();
  const auto documents = static_cast<std::uint32_t>(opened.size());
  (void)opened.schema_version();
  for (std::uint32_t document = 0; document < documents; ++document) {
    const auto& id = opened.id(document);
    (void)opened.version(document);
    (void)opened.find(id);
    (void)opened.stored(document);
  }
  std::vector<query::Query> leaves;
  std::vector<query::SortKey> sort;
  std::vector<query::Aggregation> aggregations;
  for (std::size_t field = 0; field < fields.size(); ++field) {
    const auto& name = fields[field].name;
    const auto type = fields[field].type;
    (void)opened.field_number(name);
    for (std::uint32_t document = 0; document < documents; ++document) (void)opened.holds(field, document);
    leaves.push_back({query::Exists{name}});
    if (type == FieldType::kText || type == FieldType::kKeyword) {
      (void)opened.statistics(field);
      for (std::uint32_t document = 0; document < documents; ++document) (void)opened.length(field, document);
      const auto terms = opened.term_count(field);
      for (std::uint32_t ordinal = 0; ordinal < terms; ++ordinal) {
        const auto term = opened.term(field, ordinal);
        (void)opened.document_frequency(field, term);
        (void)opened.postings(field, term);
      }
      std::string first;
      opened.walk(field, "", [&](std::string_view term, std::uint32_t) {
        if (first.empty()) first = std::string(term);
        return true;
      });
      if (!first.empty()) opened.walk(field, first.substr(0, 1), [](std::string_view, std::uint32_t) { return true; });
      leaves.push_back({query::Term{name, first}});
      leaves.push_back({query::Match{name, first + " " + first}});
      leaves.push_back({query::Phrase{name, first + " " + first}});
      leaves.push_back({query::PhrasePrefix{name, first + " " + first.substr(0, 1), 2}});
      leaves.push_back({query::Prefix{name, first.substr(0, 1)}});
      leaves.push_back({query::Wildcard{name, "*?"}});
      leaves.push_back({query::Regexp{name, ".*"}});
      leaves.push_back({query::Fuzzy{name, first + "x", 2, 0, true}});
    }
    if (type == FieldType::kWildcard) {
      // Its terms are trigrams and "": queries plan from them, then check the stored values.
      const auto terms = opened.term_count(field);
      for (std::uint32_t ordinal = 0; ordinal < terms; ++ordinal) (void)opened.postings(field, opened.term(field, ordinal));
      for (const bool fold : {false, true}) {
        leaves.push_back({query::Term{name, "src/main.c", fold}});
        leaves.push_back({query::Prefix{name, "SRC", fold}});
        leaves.push_back({query::Wildcard{name, "*ai?.c*", fold}});
        leaves.push_back({query::Regexp{name, "[a-z]+/M.*|d(o|x)cs.*", fold}});
      }
    }
    if (type == FieldType::kText || type == FieldType::kKeyword) {
      leaves.push_back({query::Term{name, "X", true}});
      leaves.push_back({query::Prefix{name, "R", true}});
      leaves.push_back({query::Wildcard{name, "?O*", true}});
      leaves.push_back({query::Regexp{name, "F.x", true}});
    }
    if (type == FieldType::kKeyword) {
      for (std::uint32_t document = 0; document < documents; ++document) (void)opened.ordinals(field, document);
      sort.push_back({name, false, false});
      aggregations.push_back({name, query::TermsAggregation{name, 3}});
    }
    if (type == FieldType::kNumber || schema::whole(type)) {
      for (std::uint32_t document = 0; document < documents; ++document)
        (void)(type == FieldType::kNumber ? opened.values(field, document).size() : opened.integers(field, document).size());
      leaves.push_back({query::Range{name, query::Bound{std::int64_t{0}, true}, {}}});
      sort.push_back({name, true, true});
      aggregations.push_back({name, query::StatsAggregation{name}});
      if (type != FieldType::kNumber) aggregations.push_back({name + "_terms", query::TermsAggregation{name, 3}});
      // A long's values reach both ends of its type: a narrow interval there asks too many buckets, refusing the lot.
      if (type == FieldType::kLong || type == FieldType::kUnsignedLong)
        aggregations.push_back({name + "_histogram", query::HistogramAggregation{name, 0x1p61}});
      else if (type != FieldType::kTime)
        aggregations.push_back({name + "_histogram", query::HistogramAggregation{name, 4}});
      else
        aggregations.push_back({name + "_histogram", query::DateHistogramAggregation{name, 3600000}});
    }
  }
  if (documents > 0) leaves.push_back({query::Ids{{opened.id(0), opened.id(documents - 1)}}});
  leaves.push_back({query::MatchAll{}});

  std::vector<bool> deleted(documents);
  for (std::uint32_t document = 0; document < documents; document += 2) deleted[document] = true;
  for (const auto& leaf : leaves) {
    try_search(opened, {}, query::Request{leaf, {}, 0, 3, {}, {}, {}});
    try_search(opened, deleted, query::Request{leaf, sort, 0, 3, {}, {}, {}});
  }
  query::Bool any;
  any.should = leaves;
  try_search(opened, {}, query::Request{{any}, sort, 0, 5, {}, aggregations, {}});
  try_search(opened, deleted, query::Request{{query::Bool{}}, {}, 0, 5, {}, aggregations, {}});
}

void open_and_exercise(std::string bytes) {
  try {
    const auto opened = Segment::open(std::move(bytes));
    exercise(opened);
  } catch (const FormatError&) {
  }
}

const Registration raw(
    "segment", [](std::span<const std::uint8_t> data) { open_and_exercise(std::string(data.begin(), data.end())); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_segments()) out.push_back(as_bytes(bytes));
      return out;
    });

// The input, its footer's checksum and magic computed for it: the mutator's edits then reach every section.
const Registration sealed(
    "segment_sealed",
    [](std::span<const std::uint8_t> data) {
      std::string bytes(data.begin(), data.end());
      segment::ByteWriter seal;
      seal.u32(segment::crc32c(bytes));
      seal.raw(segment::kMagic);
      bytes += seal.take();
      open_and_exercise(std::move(bytes));
    },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_segments()) out.push_back(as_bytes(std::string_view(bytes).substr(0, bytes.size() - kSeal)));
      return out;
    });

}  // namespace
}  // namespace fintan::fuzz
