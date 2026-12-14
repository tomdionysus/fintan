//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The index record decoder (fintan/index/record.h): bytes from a store, untrusted. It may throw only FormatError; what
// it decodes encodes again and decodes back to the same record, and every hash has its shard. Two targets: record bytes
// as given, which reach the framing and the checksum; and record bytes sealed with a checksum computed for them, which
// reach the schema and the shards past it.

#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/fuzz/fuzz.h"
#include "fintan/index/record.h"
#include "fintan/segment/encoding.h"

namespace fintan::fuzz {
namespace {

using dannan::fuzz::Registration;
using dannan::net::Bytes;
using fintan::index::IndexRecord;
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

std::vector<std::string> sample_records() {
  const Schema mail({Field{"body", FieldType::kText, true, {}, false}, Field{"from", FieldType::kKeyword, true, {}, true}});
  const IndexRecord split{mail,
                          3,
                          11,
                          {{4, 0, 99}, {7, 100, 5000}, {8, 5001, std::numeric_limits<std::uint64_t>::max()}},
                          {fintan::index::split_of({8, 5001, std::numeric_limits<std::uint64_t>::max()}, 9, 10)}};
  return {fintan::index::encode_record(fintan::index::make_record(Schema({}), 1)), fintan::index::encode_record(fintan::index::make_record(mail, 5)),
          fintan::index::encode_record(split)};
}

void decode(std::string_view bytes) {
  try {
    const auto decoded = fintan::index::decode_record(bytes);
    if (fintan::index::decode_record(fintan::index::encode_record(decoded)) != decoded) __builtin_trap();
    for (const std::uint64_t hash : {std::uint64_t{0}, std::uint64_t{1} << 63, std::numeric_limits<std::uint64_t>::max()}) {
      const auto& range = decoded.shards.at(fintan::index::shard_holding(decoded, hash));
      if (hash < range.first || hash > range.last) __builtin_trap();
    }
  } catch (const FormatError&) {
  }
}

const Registration raw(
    "record", [](std::span<const std::uint8_t> data) { decode(std::string_view(reinterpret_cast<const char*>(data.data()), data.size())); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_records()) out.push_back(to_bytes(bytes));
      return out;
    });

const Registration record_sealed(
    "record_sealed", [](std::span<const std::uint8_t> data) { decode(sealed(std::string(data.begin(), data.end()))); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_records()) out.push_back(to_bytes(std::string_view(bytes).substr(0, bytes.size() - kChecksum)));
      return out;
    });

}  // namespace
}  // namespace fintan::fuzz
