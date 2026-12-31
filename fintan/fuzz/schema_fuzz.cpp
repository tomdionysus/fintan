//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The schema decoder (fintan/schema/codec.h): bytes from a store, untrusted. It may throw only FormatError; what it
// decodes encodes again and decodes back to the same schema. Two targets: schema bytes as given, which reach the
// framing and the checksum; and schema bytes sealed with a checksum computed for them, which reach every field past it.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/fuzz/fuzz.h"
#include "fintan/schema/codec.h"
#include "fintan/segment/encoding.h"

namespace fintan::fuzz {
namespace {

using dannan::fuzz::Registration;
using dannan::net::Bytes;
using schema::Field;
using schema::FieldType;
using schema::Schema;
using segment::FormatError;

constexpr std::size_t kChecksum = 4;

Bytes to_bytes(std::string_view text) { return Bytes(text.begin(), text.end()); }

std::string sealed(std::string bytes) {
  segment::ByteWriter seal;
  seal.u32(segment::crc32c(bytes));
  return bytes + seal.take();
}

std::vector<std::string> sample_schemas() {
  Field body{"body", FieldType::kText, true, {}, false};
  body.analyser.stemming = analysis::Stemming::kEnglish;
  Field subject{"subject", FieldType::kText, false, {}, false};
  subject.analyser.fold = false;
  subject.analyser.edge_ngrams = analysis::EdgeNgrams{1, 5};
  Field from{"from", FieldType::kKeyword, true, {}, true};
  const Schema first({body, from});
  const auto second = first.evolve({body, from, subject, Field{"size", FieldType::kNumber, false, {}, false}, Field{"date", FieldType::kTime, false, {}, false},
                                    Field{"path", FieldType::kWildcard, true, {}, false}});
  return {schema::encode(Schema({})), schema::encode(first), schema::encode(second)};
}

void decode_schema(std::string_view bytes) {
  try {
    const auto decoded = schema::decode(bytes);
    if (schema::decode(schema::encode(decoded)) != decoded) __builtin_trap();
  } catch (const FormatError&) {
  }
}

const Registration raw(
    "schema", [](std::span<const std::uint8_t> data) { decode_schema(std::string_view(reinterpret_cast<const char*>(data.data()), data.size())); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_schemas()) out.push_back(to_bytes(bytes));
      return out;
    });

const Registration schema_sealed(
    "schema_sealed", [](std::span<const std::uint8_t> data) { decode_schema(sealed(std::string(data.begin(), data.end()))); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_schemas()) out.push_back(to_bytes(std::string_view(bytes).substr(0, bytes.size() - kChecksum)));
      return out;
    });

}  // namespace
}  // namespace fintan::fuzz
