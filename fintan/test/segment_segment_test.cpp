//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/segment.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/segment/encoding.h"
#include "fintan/segment/writer.h"

// A segment written and read back: its fields, documents, norms, columns and stored values, and bytes that are not
// a segment refused.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;
using fintan::schema::Value;
using fintan::segment::FieldStatistics;
using fintan::segment::FormatError;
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

Schema sample_schema() {
  Field tag = field("tag", FieldType::kKeyword, true);
  tag.fold_keyword = true;
  Field body = field("body", FieldType::kText, true);
  body.analyser.edge_ngrams = fintan::analysis::EdgeNgrams{2, 3};
  return Schema({body, tag, field("size", FieldType::kNumber), field("sent", FieldType::kTime, true), field("title", FieldType::kText)});
}

std::vector<Document> sample_documents() {
  return {
      Document{"msg-2", 7, {{"body", std::string("the quick brown fox")}, {"tag", std::string("Inbox")}, {"size", 30.0}, {"size", -1.5}}},
      Document{"msg-10", 1, {{"sent", Time{-5}}, {"sent", Time{1700000000000}}, {"title", std::string("Hello")}, {"body", std::string("fox")}}},
      Document{"a", 3, {{"tag", std::string("x")}, {"tag", std::string("y")}, {"body", std::string("")}}},
  };
}

std::string sample_bytes() {
  SegmentWriter writer(sample_schema());
  for (const auto& document : sample_documents()) writer.add(document);
  return writer.finish();
}

}  // namespace

TEST(SegmentSegment, FieldsAndDocumentsRoundTripInIdOrder) {
  const Segment segment = Segment::open(sample_bytes());
  EXPECT_EQ(segment.schema_version(), 1u);
  EXPECT_EQ(segment.fields(), sample_schema().fields());
  ASSERT_EQ(segment.size(), 3u);
  EXPECT_EQ(segment.id(0), "a");
  EXPECT_EQ(segment.id(1), "msg-10");  // bytewise
  EXPECT_EQ(segment.id(2), "msg-2");
  EXPECT_EQ(segment.version(0), 3u);
  EXPECT_EQ(segment.version(2), 7u);
  EXPECT_EQ(segment.find("msg-10"), 1u);
  EXPECT_EQ(segment.find("msg-1"), std::nullopt);
  EXPECT_EQ(segment.field_number("size"), 2u);
  EXPECT_EQ(segment.field_number("nowhere"), std::nullopt);
}

TEST(SegmentSegment, NormsCountPositionsHoldingATerm) {
  const Segment segment = Segment::open(sample_bytes());
  EXPECT_EQ(segment.length(0, 0), 0u);  // an empty body
  EXPECT_EQ(segment.length(0, 1), 1u);
  EXPECT_EQ(segment.length(0, 2), 4u);  // n-grams share their word's position
  EXPECT_EQ(segment.length(1, 0), 2u);  // a keyword's values
  EXPECT_EQ(segment.statistics(0), (FieldStatistics{2, 5}));
  EXPECT_EQ(segment.statistics(1), (FieldStatistics{2, 3}));
  EXPECT_EQ(segment.statistics(4), (FieldStatistics{1, 1}));
  EXPECT_THROW(segment.length(2, 0), std::invalid_argument);
  EXPECT_THROW(segment.statistics(9), std::invalid_argument);
}

TEST(SegmentSegment, ColumnsHoldEachDocumentsValuesAscending) {
  const Segment segment = Segment::open(sample_bytes());
  EXPECT_EQ(segment.values(2, 2), (std::vector<double>{-1.5, 30.0}));
  EXPECT_TRUE(segment.values(2, 0).empty());
  EXPECT_EQ(segment.integers(3, 1), (std::vector<std::int64_t>{-5, 1700000000000}));
  EXPECT_THROW(segment.values(3, 1), std::invalid_argument);
  EXPECT_THROW(segment.values(0, 0), std::invalid_argument);
  EXPECT_THROW(segment.values(2, 3), std::invalid_argument);
}

TEST(SegmentSegment, StoredValuesKeepTheirOrder) {
  const Segment segment = Segment::open(sample_bytes());
  using Values = std::vector<std::pair<std::string, Value>>;
  EXPECT_EQ(segment.stored(1), (Values{{"sent", Time{-5}}, {"sent", Time{1700000000000}}, {"body", std::string("fox")}}));
  EXPECT_EQ(segment.stored(2), (Values{{"body", std::string("the quick brown fox")}, {"tag", std::string("Inbox")}}));
  EXPECT_EQ(segment.stored(0), (Values{{"tag", std::string("x")}, {"tag", std::string("y")}, {"body", std::string("")}}));
}

TEST(SegmentSegment, TheWriterIsDeterministicAndRefusesWhatItCannotHold) {
  SegmentWriter reversed(sample_schema());
  const auto documents = sample_documents();
  for (auto it = documents.rbegin(); it != documents.rend(); ++it) reversed.add(*it);
  EXPECT_EQ(reversed.finish(), sample_bytes());
  EXPECT_EQ(reversed.finish(), reversed.finish());
  EXPECT_EQ(reversed.size(), 3u);
  EXPECT_THROW(reversed.add(Document{"a", 9, {}}), std::invalid_argument);
  EXPECT_THROW(reversed.add(Document{"b", 1, {{"nowhere", 1.0}}}), std::invalid_argument);
  EXPECT_THROW(reversed.add(Document{"", 1, {}}), std::invalid_argument);

  const Segment empty = Segment::open(SegmentWriter(sample_schema()).finish());
  EXPECT_EQ(empty.size(), 0u);
  EXPECT_EQ(empty.statistics(0), (FieldStatistics{0, 0}));
}

TEST(SegmentSegment, EveryTruncationAndEveryFlippedByteIsRefused) {
  const std::string bytes = sample_bytes();
  ASSERT_GT(bytes.size(), 16u);
  EXPECT_EQ(bytes.substr(0, 4), "FNTS");
  for (std::size_t length = 0; length < bytes.size(); ++length) EXPECT_THROW(Segment::open(bytes.substr(0, length)), FormatError) << length;
  for (std::size_t at = 0; at < bytes.size(); ++at) {
    std::string flipped = bytes;
    flipped[at] = static_cast<char>(flipped[at] ^ 0x10);
    EXPECT_THROW(Segment::open(flipped), FormatError) << at;
  }
  EXPECT_THROW(Segment::open(bytes + "x"), FormatError);
}

namespace {

std::uint16_t format_of(const std::string& bytes) { return fintan::segment::ByteReader(std::string_view(bytes).substr(4, 2)).u16(); }

// The bytes with their format changed and their checksum made good again, so only the format is at fault.
std::string with_format(std::string bytes, std::uint16_t format) {
  fintan::segment::ByteWriter header;
  header.u16(format);
  bytes.replace(4, 2, header.out());
  fintan::segment::ByteWriter checksum;
  checksum.u32(fintan::segment::crc32c(std::string_view(bytes).substr(0, bytes.size() - 8)));
  bytes.replace(bytes.size() - 8, 4, checksum.out());
  return bytes;
}

Schema tag_schema() {
  Field tag = field("tag", FieldType::kKeyword);
  return Schema({field("body", FieldType::kText), tag});
}

std::string with_tag(const std::string& tag) {
  SegmentWriter writer(tag_schema());
  writer.add(Document{"d", 1, {{"body", std::string("fox")}, {"tag", tag}}});
  return writer.finish();
}

std::vector<std::string> terms_of(const Segment& segment, std::size_t field) {
  std::vector<std::string> out;
  segment.walk(field, "", [&](std::string_view term, std::uint32_t) {
    out.emplace_back(term);
    return true;
  });
  return out;
}

}  // namespace

// Every segment is format 3, whatever its terms and fields, and reads back whole: a term of analysis::kMaxTermBytes and
// a field's token length included.
TEST(SegmentSegment, EverySegmentIsFormat3) {
  EXPECT_EQ(format_of(sample_bytes()), 3u);
  EXPECT_EQ(format_of(with_tag("x")), 3u);
  const std::string longest(fintan::analysis::kMaxTermBytes, 'k');
  const auto bytes = with_tag(longest);
  EXPECT_EQ(format_of(bytes), 3u);
  EXPECT_EQ(terms_of(Segment::open(bytes), 1), (std::vector<std::string>{longest}));

  Field body = field("body", FieldType::kText);
  body.analyser.max_token_length = 1000;
  const Schema wide({body});
  SegmentWriter writer(wide);
  writer.add(Document{"d", 1, {{"body", std::string("fox")}}});
  const auto written = writer.finish();
  EXPECT_EQ(format_of(written), 3u);
  EXPECT_EQ(Segment::open(written).fields(), wide.fields());
}

// A format it does not know is refused as not known; 0.1.0's are refused by name (format3_refusal_test.cpp).
TEST(SegmentSegment, AFormatItDoesNotKnowIsRefusedAsSuch) {
  try {
    Segment::open(with_format(with_tag("x"), 4));
    ADD_FAILURE() << "a format 4 segment was read";
  } catch (const FormatError& error) {
    EXPECT_NE(std::string(error.what()).find("segment: format 4 is not known"), std::string::npos) << error.what();
  }
}
