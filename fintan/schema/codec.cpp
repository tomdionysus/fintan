//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/schema/codec.h"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#include "fintan/segment/encoding.h"

namespace fintan::schema {

namespace {

using segment::ByteReader;
using segment::ByteWriter;
using segment::FormatError;

constexpr std::string_view kMagic = "FNTS";
constexpr std::uint16_t kFormat = 1;
constexpr std::size_t kChecksum = 4;

// A field's flags, one byte; any other bit is refused.
constexpr std::uint8_t kStored = 1;
constexpr std::uint8_t kFoldKeyword = 2;
constexpr std::uint8_t kFoldText = 4;
constexpr std::uint8_t kEdgeNgrams = 8;
constexpr std::uint8_t kTokenLength = 16;  // a text field's max_token_length follows, when not the default
constexpr std::uint8_t kFlags = kStored | kFoldKeyword | kFoldText | kEdgeNgrams | kTokenLength;

void check(bool ok, const char* what) {
  if (!ok) throw FormatError(std::string("fintan::schema: ") + what);
}

void encode_field(ByteWriter& out, const Field& field) {
  out.bytes(field.name);
  out.u8(static_cast<std::uint8_t>(field.type));
  const auto& analyser = field.analyser;
  std::uint8_t flags = 0;
  if (field.stored) flags |= kStored;
  if (field.fold_keyword) flags |= kFoldKeyword;
  if (analyser.fold) flags |= kFoldText;
  if (analyser.edge_ngrams) flags |= kEdgeNgrams;
  const bool token_length = analyser.max_token_length != analysis::kDefaultTokenLength;
  if (token_length) flags |= kTokenLength;
  out.u8(flags);
  out.u8(static_cast<std::uint8_t>(analyser.stemming));
  if (analyser.edge_ngrams) {
    out.varint(analyser.edge_ngrams->min);
    out.varint(analyser.edge_ngrams->max);
  }
  if (token_length) out.varint(analyser.max_token_length);
}

Field decode_field(ByteReader& in) {
  Field field;
  field.name = std::string(in.bytes(kMaxFieldName));
  const auto type = in.u8();
  check(type <= static_cast<std::uint8_t>(FieldType::kWildcard), "an unknown field type");
  field.type = static_cast<FieldType>(type);
  const auto flags = in.u8();
  check((flags & ~kFlags) == 0, "an unknown field flag");
  field.stored = flags & kStored;
  field.fold_keyword = flags & kFoldKeyword;
  field.analyser.fold = flags & kFoldText;
  const auto stemming = in.u8();
  check(stemming <= static_cast<std::uint8_t>(analysis::Stemming::kEnglish), "an unknown stemming");
  field.analyser.stemming = static_cast<analysis::Stemming>(stemming);
  if (flags & kEdgeNgrams) {
    analysis::EdgeNgrams grams;
    grams.min = in.count(analysis::kMaxEdgeNgram);
    grams.max = in.count(analysis::kMaxEdgeNgram);
    field.analyser.edge_ngrams = grams;
  }
  if (flags & kTokenLength) {
    check(field.type == FieldType::kText, "a token length on a field that is not text");
    field.analyser.max_token_length = in.count(analysis::kMaxTokenLength);
    check(field.analyser.max_token_length >= 1, "a token length of 0");
    check(field.analyser.max_token_length != analysis::kDefaultTokenLength, "a token length written though it is the default");
  }
  return field;
}

}  // namespace

std::string encode(const Schema& schema) {
  ByteWriter out;
  out.raw(kMagic);
  out.u16(kFormat);
  out.varint(schema.version());
  out.varint(schema.fields().size());
  for (const auto& field : schema.fields()) encode_field(out, field);
  out.u32(segment::crc32c(out.out()));
  return out.take();
}

Schema decode(std::string_view bytes) {
  check(bytes.size() >= kMagic.size() + 2 + kChecksum, "too short");
  const auto body = bytes.substr(0, bytes.size() - kChecksum);
  ByteReader tail(bytes.substr(body.size()));
  check(tail.u32() == segment::crc32c(body), "checksum mismatch");
  ByteReader in(body);
  check(in.raw(kMagic.size()) == kMagic, "bad magic");
  check(in.u16() == kFormat, "unknown format");
  const auto version = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
  const auto count = in.count(kMaxFields);
  std::vector<Field> fields;
  fields.reserve(count);
  for (std::uint64_t i = 0; i < count; ++i) fields.push_back(decode_field(in));
  in.expect_done();
  try {
    return Schema(std::move(fields), version);
  } catch (const std::invalid_argument& error) {
    throw FormatError(std::string("fintan::schema: ") + error.what());
  }
}

}  // namespace fintan::schema
