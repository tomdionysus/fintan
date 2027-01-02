//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/segment/encoding.h"
#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"

// Format 3's columns (segment.h, section 4): the encoding the writer takes, the bounds it writes for every block, and
// the columns open refuses. The bytes are read here by a decoder of the test's own, from the format's description, so
// the writer's bounds are checked against the documents and not against the reader.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;
using fintan::schema::Value;
using fintan::segment::ByteReader;
using fintan::segment::ByteWriter;
using fintan::segment::FormatError;
using fintan::segment::Limits;
using fintan::segment::MergeSource;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;

namespace {

constexpr std::uint8_t kAll = 0;
constexpr std::uint8_t kDense = 1;
constexpr std::uint8_t kSparse = 2;
constexpr std::uint8_t kColumns = 4;  // the section's kind

Schema one_field(FieldType type) {
  Field field;
  field.name = "f";
  field.type = type;
  return Schema({field});
}

// Each document's values of the one field, the documents named so id order is their order.
std::vector<Document> documents_of(const std::vector<std::vector<Value>>& values) {
  std::vector<Document> out;
  for (std::size_t d = 0; d < values.size(); ++d) {
    std::string id = std::to_string(d);
    id.insert(0, 6 - id.size(), '0');
    Document document{id, 1, {}};
    for (const auto& value : values[d]) document.values.emplace_back("f", value);
    out.push_back(std::move(document));
  }
  return out;
}

std::string write(FieldType type, const std::vector<std::vector<Value>>& values, Limits limits = {}) {
  SegmentWriter writer(one_field(type), limits);
  for (const auto& document : documents_of(values)) writer.add(document);
  return writer.finish();
}

// The sections of a segment by kind, and a segment made again from them with its directory and checksum good, so
// only what a test changes in a section is at fault.
std::vector<std::pair<std::uint8_t, std::string>> sections_of(const std::string& bytes) {
  ByteReader footer(std::string_view(bytes).substr(bytes.size() - 16, 8));
  const std::uint64_t directory = footer.u64();
  ByteReader in(std::string_view(bytes).substr(directory, bytes.size() - 16 - directory));
  std::vector<std::pair<std::uint8_t, std::string>> out;
  const std::uint64_t count = in.varint();
  for (std::uint64_t i = 0; i < count; ++i) {
    const std::uint8_t kind = in.u8();
    const std::uint64_t offset = in.varint();
    const std::uint64_t length = in.varint();
    out.emplace_back(kind, bytes.substr(offset, length));
  }
  return out;
}

std::string with_section(const std::string& bytes, std::uint8_t kind, const std::string& body) {
  auto sections = sections_of(bytes);
  std::string out = bytes.substr(0, 10);
  ByteWriter directory;
  directory.varint(sections.size());
  for (auto& [k, b] : sections) {
    if (k == kind) b = body;
    directory.u8(k);
    directory.varint(out.size());
    directory.varint(b.size());
    out += b;
  }
  const std::uint64_t at = out.size();
  out += directory.out();
  ByteWriter footer;
  footer.u64(at);
  out += footer.out();
  ByteWriter checksum;
  checksum.u32(fintan::segment::crc32c(out));
  out += checksum.out();
  out += "FNTS";
  return out;
}

std::string columns_of(const std::string& bytes) {
  for (const auto& [kind, body] : sections_of(bytes))
    if (kind == kColumns) return body;
  return {};
}

// One column as its bytes hold it, each value and bound by its bits.
struct Column {
  std::uint8_t encoding = 0;
  std::vector<std::uint32_t> rows;    // the documents the rows are of
  std::vector<std::uint64_t> starts;  // per row where its values begin, then the count of values
  std::vector<std::uint64_t> values;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> bounds;  // per block of 128 rows: least, greatest
};

Column decode(const std::string& body, std::size_t documents, std::size_t width) {
  ByteReader in(body);
  const auto word = [&] { return width == 4 ? std::uint64_t{in.u32()} : in.u64(); };
  Column out;
  out.encoding = in.u8();
  if (out.encoding == kSparse) {
    const std::uint32_t count = in.u32();
    for (std::uint32_t r = 0; r < count; ++r) out.rows.push_back(in.u32());
  } else {
    for (std::uint32_t d = 0; d < documents; ++d) out.rows.push_back(d);
  }
  if (out.encoding == kAll) {
    for (std::uint64_t r = 0; r <= out.rows.size(); ++r) out.starts.push_back(r);
  } else {
    std::uint64_t base = 0;
    for (std::size_t r = 0; r < out.rows.size(); ++r) {
      if (r % 128 == 0) base = in.u64();
      out.starts.push_back(base + in.u32());
    }
    out.starts.push_back(in.u64());
  }
  for (std::uint64_t i = 0; i < out.starts.back(); ++i) out.values.push_back(word());
  for (std::size_t first = 0; first < out.rows.size(); first += 128) {
    const std::uint64_t least = word();
    out.bounds.emplace_back(least, word());
  }
  in.expect_done();
  return out;
}

std::uint64_t bits(double value) { return std::bit_cast<std::uint64_t>(value); }

// Each block's least and greatest, worked out from the documents: -0.0 is the least of a block holding both zeros,
// 0.0 its greatest.
std::vector<std::pair<double, double>> expected_bounds(const std::vector<std::vector<double>>& rows) {
  std::vector<std::pair<double, double>> out;
  for (std::size_t first = 0; first < rows.size(); first += 128) {
    double least = std::numeric_limits<double>::infinity();
    double greatest = -least;
    bool negative_zero = false;
    bool positive_zero = false;
    for (std::size_t r = first; r < std::min(first + 128, rows.size()); ++r)
      for (const double value : rows[r]) {
        least = std::min(least, value);
        greatest = std::max(greatest, value);
        if (value == 0) (std::signbit(value) ? negative_zero : positive_zero) = true;
      }
    if (least == 0) least = negative_zero ? -0.0 : 0.0;
    if (greatest == 0) greatest = positive_zero ? 0.0 : -0.0;
    out.emplace_back(least, greatest);
  }
  return out;
}

std::vector<std::vector<Value>> numbers(const std::vector<std::vector<double>>& values) {
  std::vector<std::vector<Value>> out;
  for (const auto& row : values) out.emplace_back(row.begin(), row.end());
  return out;
}

// n documents, with of them spread evenly (the first among them) with the one value 1.5.
std::vector<std::vector<Value>> listed(std::size_t n, std::size_t with) {
  std::vector<std::vector<Value>> out(n);
  for (std::size_t d = 0; d < with; ++d) out[d * n / with] = {1.5};
  return out;
}

std::uint8_t encoding(FieldType type, const std::vector<std::vector<Value>>& values) { return static_cast<std::uint8_t>(columns_of(write(type, values))[0]); }

}  // namespace

TEST(SegmentColumns, AllOnlyWhereEveryDocumentHasExactlyOneValue) {
  EXPECT_EQ(encoding(FieldType::kNumber, numbers({{1}, {2}, {3}})), kAll);
  EXPECT_EQ(encoding(FieldType::kNumber, numbers({{1}, {2, 3}, {3}})), kDense);
  EXPECT_EQ(encoding(FieldType::kKeyword, {{std::string("a")}, {std::string("b")}}), kAll);
  EXPECT_EQ(encoding(FieldType::kKeyword, {{std::string("a")}, {std::string("a"), std::string("b")}}), kDense);
}

TEST(SegmentColumns, TheSmallerOfDenseAndSparseByExactSizeDenseOnATie) {
  // 128 documents, 8-byte values: dense is 8 + 128 * 4 + 24 of starts, count and bounds; sparse 4 + 4k + 8 + 4k + 8
  // + 16. Sparse is smaller up to 63 documents with a value, dense from 64.
  EXPECT_EQ(encoding(FieldType::kNumber, listed(128, 63)), kSparse);
  EXPECT_EQ(encoding(FieldType::kNumber, listed(128, 64)), kDense);
  // Keywords' 4-byte bounds move both sides alike: the same crossover.
  std::vector<std::vector<Value>> keywords(128);
  for (std::size_t d = 0; d < 63; ++d) keywords[d * 2] = {std::string("k")};
  EXPECT_EQ(encoding(FieldType::kKeyword, keywords), kSparse);
  keywords[1] = {std::string("k")};
  EXPECT_EQ(encoding(FieldType::kKeyword, keywords), kDense);
  // Three documents, one with a value: 44 bytes either way.
  EXPECT_EQ(encoding(FieldType::kNumber, listed(3, 1)), kDense);
  EXPECT_EQ(encoding(FieldType::kLong, {{std::int64_t{4}}, {}, {}}), kDense);
  EXPECT_EQ(encoding(FieldType::kNumber, listed(5, 1)), kSparse);
}

TEST(SegmentColumns, TheWritersBoundsAreEveryBlocksOwnInEachEncoding) {
  // Dense, three blocks: the middle one with no value, the last short (44 rows).
  std::vector<std::vector<double>> dense(300);
  for (std::size_t d = 0; d < 300; ++d) {
    if (d >= 128 && d < 256) continue;
    dense[d] = {static_cast<double>(d) * 0.5 - 20};
    if (d % 7 == 0) dense[d].push_back(static_cast<double>(d) * 3);
  }
  // Sparse, ten documents; all, 130 documents in two blocks.
  std::vector<std::vector<double>> sparse(300);
  for (std::size_t d = 5; d < 300; d += 30) sparse[d] = {-static_cast<double>(d), 1e300};
  std::vector<std::vector<double>> all(130);
  for (std::size_t d = 0; d < 130; ++d) all[d] = {static_cast<double>((d * 37) % 130) - 64};

  for (const auto& [values, expected] : {std::pair{dense, kDense}, std::pair{sparse, kSparse}, std::pair{all, kAll}}) {
    const std::string bytes = write(FieldType::kNumber, numbers(values));
    const Column column = decode(columns_of(bytes), values.size(), 8);
    ASSERT_EQ(column.encoding, expected);
    std::vector<std::vector<double>> rows;
    for (const auto d : column.rows) rows.push_back(values[d]);
    const auto bounds = expected_bounds(rows);
    ASSERT_EQ(column.bounds.size(), bounds.size());
    for (std::size_t b = 0; b < bounds.size(); ++b) {
      EXPECT_EQ(column.bounds[b].first, bits(bounds[b].first)) << int{expected} << " block " << b;
      EXPECT_EQ(column.bounds[b].second, bits(bounds[b].second)) << int{expected} << " block " << b;
    }
    const Segment segment = Segment::open(bytes);
    for (std::uint32_t d = 0; d < values.size(); ++d) {
      auto sorted = values[d];
      std::sort(sorted.begin(), sorted.end());
      EXPECT_EQ(segment.values(0, d), sorted) << d;
    }
  }
}

TEST(SegmentColumns, ABlockWithNoValueHoldsItsTypesGreatestThenLeast) {
  // 129 documents, the last without a value: dense, and its block of one row empty.
  const auto column = [](FieldType type, const Value& value, std::size_t width) {
    std::vector<std::vector<Value>> values(129, {value});
    values[128].clear();
    return decode(columns_of(write(type, values)), 129, width);
  };
  const auto number = column(FieldType::kNumber, 2.0, 8);
  ASSERT_EQ(number.encoding, kDense);
  EXPECT_EQ(number.bounds[1], (std::pair{bits(std::numeric_limits<double>::infinity()), bits(-std::numeric_limits<double>::infinity())}));
  EXPECT_EQ(number.bounds[0], (std::pair{bits(2.0), bits(2.0)}));
  const std::pair<std::uint64_t, std::uint64_t> signed_empty{std::numeric_limits<std::int64_t>::max(), std::uint64_t{1} << 63};
  EXPECT_EQ(column(FieldType::kLong, std::int64_t{-3}, 8).bounds[1], signed_empty);
  EXPECT_EQ(column(FieldType::kTime, Time{-3}, 8).bounds[1], signed_empty);
  // An unsigned long is written as it is, unshifted, its bounds too.
  const auto unsigned_long = column(FieldType::kUnsignedLong, std::numeric_limits<std::uint64_t>::max(), 8);
  EXPECT_EQ(unsigned_long.bounds[1], (std::pair{std::numeric_limits<std::uint64_t>::max(), std::uint64_t{0}}));
  EXPECT_EQ(unsigned_long.values[0], std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(column(FieldType::kLong, std::int64_t{-3}, 8).values[0], static_cast<std::uint64_t>(std::int64_t{-3}));
  const auto keyword = column(FieldType::kKeyword, std::string("k"), 4);
  EXPECT_EQ(keyword.bounds[1], (std::pair{std::uint64_t{std::numeric_limits<std::uint32_t>::max()}, std::uint64_t{0}}));
  EXPECT_EQ(keyword.bounds[0], (std::pair{std::uint64_t{0}, std::uint64_t{0}}));
}

TEST(SegmentColumns, NegativeZeroIsTheLeastAndZeroTheGreatestAlikeInAWriteAndAMerge) {
  const std::vector<std::vector<double>> values{{0.0, -0.0}, {1.0}, {-0.0}};
  const std::string bytes = write(FieldType::kNumber, numbers(values));
  const Column column = decode(columns_of(bytes), 3, 8);
  EXPECT_EQ(column.values, (std::vector<std::uint64_t>{bits(-0.0), bits(0.0), bits(1.0), bits(-0.0)}));
  EXPECT_EQ(column.bounds[0], (std::pair{bits(-0.0), bits(1.0)}));
  const Column zeros = decode(columns_of(write(FieldType::kNumber, numbers({{0.0}, {-0.0}}))), 2, 8);
  EXPECT_EQ(zeros.bounds[0], (std::pair{bits(-0.0), bits(0.0)}));

  SegmentWriter reversed(one_field(FieldType::kNumber));
  auto documents = documents_of(numbers({{-0.0, 0.0}, {1.0}, {-0.0}}));
  for (auto it = documents.rbegin(); it != documents.rend(); ++it) reversed.add(*it);
  EXPECT_EQ(reversed.finish(), bytes);
  const Segment segment = Segment::open(bytes);
  EXPECT_EQ(fintan::segment::merge(one_field(FieldType::kNumber), {MergeSource{&segment, {}}}), bytes);
}

namespace {

// Three documents, a number field, dense: {1}, {}, {2, 3}. Its bytes: the encoding (0), the base (1), the rows' starts
// (9, 13, 17), the count (21), the values (29, 37, 45), the least (53) and greatest (61) of the block.
std::string dense_three() { return write(FieldType::kNumber, numbers({{1}, {}, {2, 3}})); }

std::string at(std::string body, std::size_t offset, const std::string& with) { return body.replace(offset, with.size(), with); }

std::string u32(std::uint32_t value) {
  ByteWriter out;
  out.u32(value);
  return out.out();
}

std::string u64(std::uint64_t value) {
  ByteWriter out;
  out.u64(value);
  return out.out();
}

std::string f64(double value) {
  ByteWriter out;
  out.f64(value);
  return out.out();
}

void expect_refused(const std::string& bytes, const std::string& body, const char* what) {
  EXPECT_THROW(Segment::open(with_section(bytes, kColumns, body)), FormatError) << what;
}

}  // namespace

TEST(SegmentColumns, OpenRefusesAColumnItsDescriptionDoesNotAllow) {
  const std::string bytes = dense_three();
  const std::string body = columns_of(bytes);
  ASSERT_EQ(body.size(), 69u);
  ASSERT_EQ(body[0], static_cast<char>(kDense));
  EXPECT_NO_THROW(Segment::open(with_section(bytes, kColumns, body)));  // the helper alone changes nothing

  expect_refused(bytes, at(body, 0, "\x03"), "an unknown encoding");
  expect_refused(bytes, at(body, 1, u64(1)), "a first start past 0");
  expect_refused(bytes, at(body, 13, u32(2)), "starts that fall");  // 0, 2, 1
  expect_refused(bytes, at(body, 21, u64(0)), "a count below the last start");
  expect_refused(bytes, at(body, 21, u64(std::numeric_limits<std::uint64_t>::max())), "a count past the bytes");
  expect_refused(bytes, at(body, 37, f64(3) + f64(2)), "values out of order within a document");
  expect_refused(bytes, at(at(body, 29, f64(std::nan(""))), 53, f64(std::nan(""))), "a value that is not finite");
  expect_refused(bytes, at(body, 61, f64(4)), "a greatest that is not the block's");
  expect_refused(bytes, at(body, 53, f64(0.5)), "a least that is not the block's");

  // Sparse, five documents and only the first with a value: the encoding (0), the count (1), the row (5), the base
  // (9), the start (17), the count of values (21), the value (29), the bounds (37, 45).
  const std::string sparse = write(FieldType::kNumber, listed(5, 1));
  const std::string listing = columns_of(sparse);
  ASSERT_EQ(listing.size(), 53u);
  ASSERT_EQ(listing[0], static_cast<char>(kSparse));
  expect_refused(sparse, at(listing, 5, u32(5)), "a document past the segment's");
  expect_refused(sparse, at(listing, 1, u32(std::numeric_limits<std::uint32_t>::max())), "a count past the bytes");
  expect_refused(sparse, at(listing, 1, u32(6)), "more documents listed than the segment holds");
  expect_refused(sparse, at(listing, 21, u64(0)).substr(0, 29) + listing.substr(37), "a listed document with no value");

  // A keyword's ordinals in a document are distinct: {0, 1} made {1, 1}, the bounds made to agree.
  const std::string keyword = write(FieldType::kKeyword, {{std::string("a"), std::string("b")}});
  const std::string ordinals = columns_of(keyword);
  ASSERT_EQ(ordinals[0], static_cast<char>(kDense));  // one document with two values
  EXPECT_NO_THROW(Segment::open(with_section(keyword, kColumns, ordinals)));
  expect_refused(keyword, at(at(ordinals, ordinals.size() - 16, u32(1)), ordinals.size() - 8, u32(1)), "an ordinal twice");
}

// A column with no rows holds a count of values of 0: nothing else ties it, and the next column is read from the bytes
// after it. A second column follows the empty one, so the check of what is left cannot refuse it in its place.
TEST(SegmentColumns, OpenRefusesACountOfValuesOnAColumnWithNoRows) {
  Field a;
  a.name = "a";
  a.type = FieldType::kNumber;
  Field b = a;
  b.name = "b";
  SegmentWriter writer(Schema({a, b}));
  for (const auto& document : documents_of(numbers({{1}, {2}, {3}}))) {
    Document only_b = document;
    for (auto& value : only_b.values) value.first = "b";
    writer.add(only_b);
  }
  const std::string bytes = writer.finish();
  const std::string body = columns_of(bytes);
  // a: sparse (0), no rows (1), the count of values (5); then b's column from 13, every document one value.
  ASSERT_EQ(body[0], static_cast<char>(kSparse));
  ASSERT_EQ(body.substr(1, 12), u32(0) + u64(0));
  ASSERT_EQ(body[13], static_cast<char>(kAll));
  EXPECT_NO_THROW(Segment::open(with_section(bytes, kColumns, body)));
  expect_refused(bytes, at(body, 5, u64(5)), "a count of values on a column with no rows");
}

TEST(SegmentColumns, AWriteAndAMergeRefuseWhatPassesALimit) {
  const auto pairs = [](std::size_t n) { return numbers(std::vector<std::vector<double>>(n, {1, 2})); };
  EXPECT_NO_THROW(write(FieldType::kNumber, pairs(2), Limits{.block_values = 3}));  // starts 0, 2
  EXPECT_THROW(write(FieldType::kNumber, pairs(3), Limits{.block_values = 3}), std::invalid_argument);
  EXPECT_NO_THROW(write(FieldType::kNumber, pairs(129), Limits{.block_values = 254}));  // the second block's base is 256
  EXPECT_THROW(write(FieldType::kNumber, pairs(129), Limits{.block_values = 253}), std::invalid_argument);

  const std::vector<std::vector<Value>> keywords{{std::string("a")}, {std::string("b")}, {std::string("a"), std::string("c")}};
  EXPECT_THROW(write(FieldType::kKeyword, keywords, Limits{.keyword_terms = 2}), std::invalid_argument);
  EXPECT_NO_THROW(write(FieldType::kKeyword, keywords, Limits{.keyword_terms = 3}));

  const Segment segment = Segment::open(write(FieldType::kNumber, pairs(3)));
  EXPECT_THROW(fintan::segment::merge(one_field(FieldType::kNumber), {MergeSource{&segment, {}}}, Limits{.block_values = 3}), std::invalid_argument);
  EXPECT_NO_THROW(fintan::segment::merge(one_field(FieldType::kNumber), {MergeSource{&segment, {false, false, true}}}, Limits{.block_values = 3}));
}
