//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "fintan/schema/codec.h"
#include "fintan/segment/encoding.h"

// A schema's bytes: every field kind and option comes back as it went, and bytes that are not a schema, or name one no
// Schema can hold, are refused as a format error.

using fintan::analysis::EdgeNgrams;
using fintan::analysis::Stemming;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::segment::ByteWriter;
using fintan::segment::FormatError;

namespace {

Field field(std::string name, FieldType type) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  return out;
}

Schema every_kind() {
  Field body = field("body", FieldType::kText);
  body.stored = true;
  body.analyser.stemming = Stemming::kEnglish;
  Field subject = field("subject", FieldType::kText);
  subject.analyser.fold = false;
  subject.analyser.edge_ngrams = EdgeNgrams{2, 9};
  Field from = field("from", FieldType::kKeyword);
  from.fold_keyword = true;
  from.stored = true;
  const Schema first({body, from});
  return first.evolve({body, from, subject, field("size", FieldType::kNumber), field("date", FieldType::kTime)});
}

// Sealed bytes of this format, whose body the test writes: a version, a field count, then each field as given.
struct Body {
  ByteWriter out;

  Body(std::uint64_t version, std::uint64_t fields) {
    out.raw("FNTS");
    out.u16(fintan::segment::kFileFormat);
    out.varint(version);
    out.varint(fields);
  }

  Body& add(std::string_view name, std::uint8_t type, std::uint8_t flags, std::uint8_t stemming) {
    out.bytes(name);
    out.u8(type);
    out.u8(flags);
    out.u8(stemming);
    return *this;
  }

  Body& varint(std::uint64_t value) {
    out.varint(value);
    return *this;
  }

  std::string sealed() {
    out.u32(fintan::segment::crc32c(out.out()));
    return out.take();
  }
};

constexpr std::uint8_t kText = 0;
constexpr std::uint8_t kKeyword = 1;
constexpr std::uint8_t kFold = 4;          // a text field's default, folded
constexpr std::uint8_t kTokenLength = 16;  // a text field's max_token_length follows, a varint, when not the default

}  // namespace

TEST(SchemaCodec, GivesBackEveryFieldKindAndOption) {
  const auto schema = every_kind();
  ASSERT_EQ(schema.version(), 2u);
  const auto back = fintan::schema::decode(fintan::schema::encode(schema));
  EXPECT_EQ(back, schema);
  EXPECT_EQ(back.version(), 2u);
  ASSERT_EQ(back.fields().size(), 5u);
  EXPECT_EQ(back.fields()[2].analyser.edge_ngrams, (EdgeNgrams{2, 9}));
  EXPECT_EQ(fintan::schema::decode(fintan::schema::encode(Schema({}))), Schema({}));
}

TEST(SchemaCodec, AWellFormedBodyDecodes) {
  // The test's own writer agrees with the codec, so the refusals below are each refused for their one fault.
  const auto schema = fintan::schema::decode(Body(3, 2).add("a", kText, kFold, 0).add("b", kKeyword, kFold, 0).sealed());
  EXPECT_EQ(schema.version(), 3u);
  ASSERT_EQ(schema.fields().size(), 2u);
  EXPECT_EQ(schema.fields()[1].type, FieldType::kKeyword);
}

TEST(SchemaCodec, RefusesBytesThatAreNotASchema) {
  const auto bytes = fintan::schema::encode(every_kind());
  EXPECT_THROW(fintan::schema::decode(""), FormatError);
  EXPECT_THROW(fintan::schema::decode(std::string_view(bytes).substr(0, bytes.size() - 1)), FormatError);
  auto flipped = bytes;
  flipped[10] = static_cast<char>(flipped[10] ^ 0x20);
  EXPECT_THROW(fintan::schema::decode(flipped), FormatError);
  auto manifest = Body(1, 0).sealed();
  manifest[3] = 'M';
  ByteWriter resealed;
  resealed.raw(std::string_view(manifest).substr(0, manifest.size() - 4));
  resealed.u32(fintan::segment::crc32c(resealed.out()));
  EXPECT_THROW(fintan::schema::decode(resealed.take()), FormatError);
}

TEST(SchemaCodec, RefusesASealedBodyNoSchemaCanHold) {
  EXPECT_THROW(fintan::schema::decode(Body(0, 0).sealed()), FormatError);                                 // version 0
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", 4, 0, 0).sealed()), FormatError);               // a type
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kText, 32 | kFold, 0).sealed()), FormatError);  // a flag
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kText, kFold, 2).sealed()), FormatError);       // stemming
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("_id", kKeyword, kFold, 0).sealed()), FormatError);  // a name
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kKeyword, 0, 0).sealed()), FormatError);        // unfolded
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kText, kFold | 2, 0).sealed()), FormatError);   // whole fold
  EXPECT_THROW(fintan::schema::decode(Body(1, 2).add("a", kText, kFold, 0).add("a", kText, kFold, 0).sealed()), FormatError);
  EXPECT_THROW(fintan::schema::decode(Body(1, 2).add("a", kText, kFold, 0).sealed()), FormatError);  // one short
  EXPECT_THROW(fintan::schema::decode(Body(1, 1001).sealed()), FormatError);                         // too many
  EXPECT_THROW(fintan::schema::decode(Body(std::uint64_t{1} << 32, 0).sealed()), FormatError);       // past u32

  Body grams(1, 1);
  grams.add("a", kText, kFold | 8, 0);
  grams.out.varint(3);
  grams.out.varint(2);  // max below min
  EXPECT_THROW(fintan::schema::decode(grams.sealed()), FormatError);

  Body trailing(1, 0);
  trailing.out.u8(0);
  EXPECT_THROW(fintan::schema::decode(trailing.sealed()), FormatError);
}

// A text field's max_token_length is written only when it is not the default, 255, under a flag of its own: a schema
// that keeps the default is the same bytes as before, and a reader older than the flag refuses only a schema that has
// it, as an unknown flag.
TEST(SchemaCodec, ATokenLengthIsWrittenOnlyWhenNotTheDefault) {
  Field body = field("body", FieldType::kText);
  const auto plain = fintan::schema::encode(Schema({body}));
  EXPECT_EQ(plain, Body(1, 1).add("body", kText, kFold, 0).sealed());
  body.analyser.max_token_length = fintan::analysis::kMaxTokenLength;
  const Schema wide({body});
  const auto bytes = fintan::schema::encode(wide);
  EXPECT_EQ(bytes, Body(1, 1).add("body", kText, kFold | kTokenLength, 0).varint(fintan::analysis::kMaxTokenLength).sealed());
  EXPECT_EQ(fintan::schema::decode(bytes), wide);
  EXPECT_EQ(fintan::schema::decode(plain).fields()[0].analyser.max_token_length, fintan::analysis::kDefaultTokenLength);
}

TEST(SchemaCodec, RefusesATokenLengthNoAnalyserCanHave) {
  for (const std::uint64_t length :
       {std::uint64_t{0}, std::uint64_t{fintan::analysis::kMaxTokenLength + 1}, std::uint64_t{fintan::analysis::kDefaultTokenLength}})
    EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kText, kFold | kTokenLength, 0).varint(length).sealed()), FormatError) << length;
  EXPECT_THROW(fintan::schema::decode(Body(1, 1).add("a", kKeyword, kFold | kTokenLength, 0).varint(5).sealed()), FormatError);  // not text
}

TEST(SchemaCodec, GivesBackAWildcardField) {
  Field content = field("content", FieldType::kWildcard);
  content.stored = true;
  const Schema schema({content});
  EXPECT_EQ(fintan::schema::decode(fintan::schema::encode(schema)), schema);
}
