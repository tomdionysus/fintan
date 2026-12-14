//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/schema/schema.h"

// An index's record (design 4, "Shards"): its schema, which creation of its name it is, and its shards, each holding the documents whose id hashes into its
// range. The ranges cover every hash, in order, without a gap or an overlap, so every id has one shard. A shard's number
// is its manifests' place, `{index}/{shard}/`, and its lease's, `fintan/{index}/{shard}`; numbers are never reused within
// a record, so a split's children never meet their parent's registers.
//
// The bytes: "FNTR", u16 format 1, the schema's own sealed bytes (fintan/schema/codec.h), varint the incarnation, varint
// the next shard number,
// varint the count of shards, then per shard varint its number and u64 the first and last hashes of its range, little
// endian; the whole sealed with a CRC-32C.

namespace fintan::index {

// The most shards one index holds (Elasticsearch's index.number_of_shards bound).
inline constexpr std::size_t kMaxShards = 1024;

// The ids whose hash is from `first` to `last`, both included.
struct ShardRange {
  std::uint32_t shard = 0;
  std::uint64_t first = 0;
  std::uint64_t last = std::numeric_limits<std::uint64_t>::max();
  bool operator==(const ShardRange&) const = default;
};

struct IndexRecord {
  schema::Schema schema;
  // Which creation of the name this is, from 1: a drop and a create make the next, so a writer of an earlier one, whose
  // record was dropped and made again alike, knows it is not this one's.
  std::uint64_t incarnation = 1;
  std::uint32_t next_shard = 1;    // greater than every shard's number
  std::vector<ShardRange> shards;  // by range, ascending
  bool operator==(const IndexRecord&) const = default;
};

// A first record of `shards` shards, numbered from 0, splitting the hashes evenly. Throws std::invalid_argument for 0 shards
// or more than kMaxShards.
IndexRecord make_record(schema::Schema schema, std::size_t shards);

// The id's hash: FNV-1a 64 over its bytes, then SplitMix64's finaliser, so ids differing only at their end spread over
// every range. Fixed here for ever: a record's ranges are of it.
std::uint64_t id_hash(std::string_view id);

// The place in record.shards of the shard holding the hash.
std::size_t shard_holding(const IndexRecord& record, std::uint64_t hash);

std::string encode_record(const IndexRecord& record);

// Throws segment::FormatError for bytes not a record, the schema's included, or shards that do not cover every hash in
// order once each, number a shard twice or at next_shard or past it, or count none or past kMaxShards, or an
// incarnation of 0.
IndexRecord decode_record(std::string_view bytes);

}  // namespace fintan::index
