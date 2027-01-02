//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/segment/searcher.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"

// A request's fields, as Elasticsearch's docvalue_fields: each hit given carries the fields' values from the index's
// columns, a keyword's distinct terms ascending, a number's or time's values ascending, none for a field it lacks. They
// are read for the hits given only, never for every match, and from the part that holds the document live.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;
using fintan::segment::Part;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;
namespace query = fintan::query;

namespace {

using Values = std::vector<query::SortValue>;

Schema schema() {
  return Schema({Field{"path", FieldType::kKeyword, false, {}, false}, Field{"n", FieldType::kNumber, false, {}, false},
                 Field{"t", FieldType::kTime, false, {}, false}, Field{"body", FieldType::kText, false, {}, false},
                 Field{"content", FieldType::kWildcard, true, {}, false}});
}

Segment segment_of(const std::vector<Document>& documents) {
  SegmentWriter writer(schema());
  for (const auto& document : documents) writer.add(document);
  return Segment::open(writer.finish());
}

Document numbered(std::size_t n) {
  return Document{
      "d" + std::to_string(n),
      1,
      {{"path", std::string("src/" + std::to_string(n) + ".cpp")}, {"n", static_cast<double>(n)}, {"t", Time{static_cast<std::int64_t>(n) * 1000}}}};
}

query::Request sorted_by_n(std::size_t from, std::size_t size, std::vector<std::string> fields) {
  query::Request request;
  request.query = {query::MatchAll{}};
  request.sort.push_back({"n", true, false});
  request.from = from;
  request.size = size;
  request.fields = std::move(fields);
  return request;
}

}  // namespace

// The cost, held without a clock: of fifty matches, only the window asked (from + size) has its fields read.
TEST(SegmentFields, GivesEachHitItsValuesReadForTheWindowOnly) {
  std::vector<Document> documents;
  for (std::size_t n = 0; n < 50; ++n) documents.push_back(numbered(n));
  const Segment segment = segment_of(documents);
  fintan::segment::Work work;
  const auto results = fintan::segment::search(segment, {}, sorted_by_n(5, 3, {"path", "n", "t", "absent"}), &work);
  ASSERT_EQ(results.total, 50u);
  ASSERT_EQ(results.hits.size(), 3u);
  EXPECT_EQ(work.fields_read, 8u);
  for (std::size_t k = 0; k < 3; ++k) {
    const auto n = 5 + k;
    const auto& hit = results.hits[k];
    EXPECT_EQ(hit.id, "d" + std::to_string(n));
    ASSERT_EQ(hit.fields.size(), 4u);
    EXPECT_EQ(hit.fields[0], (Values{std::string("src/" + std::to_string(n) + ".cpp")}));
    EXPECT_EQ(hit.fields[1], (Values{static_cast<double>(n)}));
    EXPECT_EQ(hit.fields[2], (Values{static_cast<std::int64_t>(n) * 1000}));
    EXPECT_EQ(hit.fields[3], Values{});
  }
  // None asked, none read.
  fintan::segment::Work none;
  const auto plain = fintan::segment::search(segment, {}, sorted_by_n(5, 3, {}), &none);
  EXPECT_EQ(none.fields_read, 0u);
  EXPECT_TRUE(plain.hits[0].fields.empty());
}

TEST(SegmentFields, GivesAKeywordsDistinctTermsAscendingAndNothingForAFieldTheDocumentLacks) {
  const Segment segment = segment_of(
      {Document{"a", 1, {{"path", std::string("z")}, {"path", std::string("b")}, {"path", std::string("z")}}}, Document{"b", 1, {{"n", 2.0}, {"n", -1.0}}}});
  query::Request request;
  request.query = {query::Ids{{"a", "b"}}};
  request.fields = {"path", "n"};
  const auto results = fintan::segment::search(segment, {}, request);
  ASSERT_EQ(results.hits.size(), 2u);
  for (const auto& hit : results.hits)
    EXPECT_EQ(hit.fields, hit.id == "a" ? (std::vector<Values>{{std::string("b"), std::string("z")}, {}}) : (std::vector<Values>{{}, {-1.0, 2.0}})) << hit.id;
}

// A document put again is deleted from the segment that held it: its values come from the part that holds it live.
TEST(SegmentFields, ReadsADocumentFromThePartThatHoldsItLive) {
  const Segment old_part = segment_of({Document{"a", 1, {{"path", std::string("old")}}}, numbered(1)});
  const Segment new_part = segment_of({Document{"a", 2, {{"path", std::string("new")}}}});
  const std::vector<bool> old_deleted{true, false};
  const std::vector<bool> none;
  query::Request request;
  request.query = {query::Ids{{"a"}}};
  request.fields = {"path"};
  const auto results = fintan::segment::search(std::vector<Part>{{old_part, old_deleted}, {new_part, none}}, request);
  ASSERT_EQ(results.hits.size(), 1u);
  EXPECT_EQ(results.hits[0].fields, (std::vector<Values>{{std::string("new")}}));
}

TEST(SegmentFields, RefusesATextOrWildcardField) {
  const Segment segment = segment_of({numbered(1)});
  EXPECT_THROW(fintan::segment::search(segment, {}, sorted_by_n(0, 10, {"body"})), std::invalid_argument);
  EXPECT_THROW(fintan::segment::search(segment, {}, sorted_by_n(0, 10, {"content"})), std::invalid_argument);
}
