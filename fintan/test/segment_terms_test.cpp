//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"

// A segment's terms: the dictionary in blocks, postings with positions and offsets, walks, and keyword ordinals.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::segment::Offset;
using fintan::segment::Posting;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;

namespace {

Field field(std::string name, FieldType type, bool stored = false) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  out.stored = stored;
  return out;
}

std::string word(int i) {
  char out[8];
  std::snprintf(out, sizeof out, "t%03d", i);
  return out;
}

// Fields: 0 body (stored text), 1 title (text), 2 tag (folded keyword), 3 words (text), 4 size (number).
Segment sample() {
  Field tag = field("tag", FieldType::kKeyword);
  tag.fold_keyword = true;
  SegmentWriter writer(Schema(
      {field("body", FieldType::kText, true), field("title", FieldType::kText), tag, field("words", FieldType::kText), field("size", FieldType::kNumber)}));
  writer.add(Document{"a", 1, {{"body", std::string("red fox. Red dog")}, {"tag", std::string("x")}, {"tag", std::string("y")}, {"tag", std::string("x")}}});
  writer.add(Document{"b", 1, {{"body", std::string("the fox")}, {"body", std::string("fox")}, {"size", 2.0}}});
  writer.add(Document{"c", 1, {{"title", std::string("fox")}, {"tag", std::string("Y")}}});
  std::string words;
  for (int i = 99; i >= 0; --i) words += word(i) + " ";
  writer.add(Document{"d", 1, {{"words", words}}});
  writer.add(Document{"e", 1, {{"title", std::string("...")}}});  // a value holding no term
  return Segment::open(writer.finish());
}

std::vector<std::pair<std::string, std::uint32_t>> walked(const Segment& segment, std::size_t field, std::string_view prefix, std::size_t stop_after = 1000) {
  std::vector<std::pair<std::string, std::uint32_t>> out;
  segment.walk(field, prefix, [&](std::string_view term, std::uint32_t frequency) {
    out.emplace_back(std::string(term), frequency);
    return out.size() < stop_after;
  });
  return out;
}

}  // namespace

TEST(SegmentTerms, PostingsHoldDocumentsPositionsAndOffsets) {
  const Segment segment = sample();
  EXPECT_EQ(segment.postings(0, "red"), (std::vector<Posting>{{0, 2, {0, 2}, {{0, 0, 3}, {0, 9, 12}}}}));
  // The second value starts 100 past the first's last position.
  EXPECT_EQ(segment.postings(0, "fox"), (std::vector<Posting>{{0, 1, {1}, {{0, 4, 7}}}, {1, 2, {1, 101}, {{0, 4, 7}, {1, 0, 3}}}}));
  EXPECT_EQ(segment.postings(1, "fox"), (std::vector<Posting>{{2, 1, {0}, {}}}));  // not stored: no offsets
  EXPECT_EQ(segment.postings(2, "x"), (std::vector<Posting>{{0, 2, {}, {}}}));     // a keyword: no positions
  EXPECT_EQ(segment.postings(2, "y"), (std::vector<Posting>{{0, 1, {}, {}}, {2, 1, {}, {}}}));
  EXPECT_TRUE(segment.postings(0, "cat").empty());
  EXPECT_EQ(segment.document_frequency(0, "fox"), 2u);
  EXPECT_EQ(segment.document_frequency(0, "cat"), 0u);
  EXPECT_EQ(segment.document_frequency(2, "Y"), 0u);  // folded when written
}

TEST(SegmentTerms, DocumentsAreThePostingsWithoutPositions) {
  const Segment segment = sample();
  EXPECT_EQ(segment.documents(0, "fox"), (std::vector<Posting>{{0, 1, {}, {}}, {1, 2, {}, {}}}));  // stored text
  EXPECT_EQ(segment.documents(1, "fox"), (std::vector<Posting>{{2, 1, {}, {}}}));                  // text
  EXPECT_EQ(segment.documents(2, "y"), (std::vector<Posting>{{0, 1, {}, {}}, {2, 1, {}, {}}}));    // a keyword
  EXPECT_EQ(segment.documents(3, word(7)), (std::vector<Posting>{{3, 1, {}, {}}}));
  EXPECT_TRUE(segment.documents(0, "cat").empty());
}

TEST(SegmentTerms, TermsAreInByteOrderByOrdinal) {
  const Segment segment = sample();
  EXPECT_EQ(segment.term_count(0), 4u);
  EXPECT_EQ(segment.term(0, 0), "dog");
  EXPECT_EQ(segment.term(0, 3), "the");
  EXPECT_EQ(segment.term_count(3), 100u);
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(segment.term(3, static_cast<std::uint32_t>(i)), word(i));
    EXPECT_EQ(segment.document_frequency(3, word(i)), 1u) << word(i);
  }
  EXPECT_EQ(segment.document_frequency(3, "t1"), 0u);
  EXPECT_EQ(segment.document_frequency(3, "t0995"), 0u);
  EXPECT_EQ(segment.document_frequency(3, "a"), 0u);
  EXPECT_EQ(segment.document_frequency(3, "z"), 0u);
  EXPECT_EQ(segment.term_count(1), 1u);
  EXPECT_THROW(segment.term(0, 4), std::invalid_argument);
}

TEST(SegmentTerms, AWalkGivesThePrefixsTermsInOrderAcrossBlocks) {
  const Segment segment = sample();
  const auto all = walked(segment, 3, "");
  ASSERT_EQ(all.size(), 100u);
  EXPECT_EQ(all.front(), (std::pair<std::string, std::uint32_t>{"t000", 1}));
  EXPECT_EQ(all.back().first, "t099");
  const auto thirties = walked(segment, 3, "t03");  // blocks 0 and 1
  ASSERT_EQ(thirties.size(), 10u);
  EXPECT_EQ(thirties.front().first, "t030");
  EXPECT_EQ(thirties.back().first, "t039");
  EXPECT_EQ(walked(segment, 3, "t1").size(), 0u);
  EXPECT_EQ(walked(segment, 3, "t099").size(), 1u);
  EXPECT_EQ(walked(segment, 3, "", 3).size(), 3u);  // stopped
  EXPECT_EQ(walked(segment, 0, "f"), (std::vector<std::pair<std::string, std::uint32_t>>{{"fox", 2}}));
}

TEST(SegmentTerms, KeywordColumnsHoldDistinctOrdinals) {
  const Segment segment = sample();
  EXPECT_EQ(segment.ordinals(2, 0), (std::vector<std::uint32_t>{0, 1}));  // x, y, x
  EXPECT_TRUE(segment.ordinals(2, 1).empty());
  EXPECT_EQ(segment.ordinals(2, 2), (std::vector<std::uint32_t>{1}));
  EXPECT_EQ(segment.term(2, 1), "y");
}

TEST(SegmentTerms, HoldsSaysWhichFieldsADocumentGives) {
  const Segment segment = sample();
  EXPECT_TRUE(segment.holds(0, 0));
  EXPECT_FALSE(segment.holds(1, 0));
  EXPECT_TRUE(segment.holds(2, 0));
  EXPECT_FALSE(segment.holds(4, 0));
  EXPECT_TRUE(segment.holds(4, 1));
  EXPECT_TRUE(segment.holds(1, 4));  // a value, though no term
  EXPECT_EQ(segment.length(1, 4), 0u);
  EXPECT_EQ(segment.statistics(1), (fintan::segment::FieldStatistics{1, 1}));
  EXPECT_THROW(segment.holds(5, 0), std::invalid_argument);
  EXPECT_THROW(segment.holds(0, 5), std::invalid_argument);
}

TEST(SegmentTerms, OtherFieldsHaveNoTerms) {
  const Segment segment = sample();
  EXPECT_THROW(segment.term_count(4), std::invalid_argument);
  EXPECT_THROW(segment.postings(4, "2"), std::invalid_argument);
  EXPECT_THROW(segment.walk(9, "", [](std::string_view, std::uint32_t) { return true; }), std::invalid_argument);
  EXPECT_THROW(segment.ordinals(0, 0), std::invalid_argument);
  EXPECT_THROW(segment.ordinals(2, 5), std::invalid_argument);
}
