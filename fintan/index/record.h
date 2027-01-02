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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/schema/schema.h"

// An index's record (design 4, "Shards"): its schema, which creation of its name it is, and its shards, each holding the documents whose id hashes into its
// range. The ranges cover every hash, in order, without a gap or an overlap, so every id has one shard. A shard's number
// is its manifests' place, `{index}/{shard}/`, and its lease's, `fintan/{index}/{shard}`; numbers are never reused within
// a record, so a split's children never meet their parent's registers.
//
// The bytes: "FNTR", u16 format 3 (segment::kFileFormat), u64 the incarnation, the schema's own sealed bytes
// (fintan/schema/codec.h), varint the next shard number, varint the count of shards, then per shard varint its number and u64 the first and last hashes of its
// range, little endian; varint the count of splits, then per split varint the parent's number and each child's number, first and last hashes, the lower half
// first; the whole sealed with a CRC-32C. Every later format keeps four things where they are: the magic, the format,
// the u64 incarnation straight after it and the closing CRC-32C of all before it, so a release reads the incarnation of a
// record written by a later one.
//
// A split is building: its children are written beside their parent, which serves until the record switches to them.
// Readers and the host's acknowledgement pass the children over until then.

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

// A shard's children while they are built: the lower and upper halves of its range, numbered afresh.
struct Split {
  std::uint32_t parent = 0;
  ShardRange low;
  ShardRange high;
  bool operator==(const Split&) const = default;
};

struct IndexRecord {
  schema::Schema schema;
  // Which creation of the name this is, from 1: a drop and a create make the next, so a writer of an earlier one, whose
  // record was dropped and made again alike, knows it is not this one's.
  std::uint64_t incarnation = 1;
  std::uint32_t next_shard = 1;    // greater than every shard's number
  std::vector<ShardRange> shards;  // by range, ascending
  std::vector<Split> splits;       // by parent, ascending; at most one per shard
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

// The parent's halves, numbered `low` and `high`: the lower [first, middle], the upper the rest. Throws
// std::invalid_argument for a range of one hash.
Split split_of(const ShardRange& parent, std::uint32_t low, std::uint32_t high);

std::string encode_record(const IndexRecord& record);

// Throws segment::FormatError for bytes not a record, the schema's included, or shards that do not cover every hash in
// order once each, number a shard twice or at next_shard or past it, or count none or past kMaxShards, or an
// incarnation of 0; or a split whose parent is not a shard, or split twice, or whose children are not its range's
// halves, low then high, each of at least one hash, or are numbered as any other shard or at next_shard or past it.
IndexRecord decode_record(std::string_view bytes);

// The incarnation of a record of format 3 or any later one, which all hold it as a u64 straight after the format, read
// without the rest once the closing CRC-32C holds, so a drop keeps the count for a record it cannot read. None for Fintan
// 0.1.0's record, which has no such place, for a record whose checksum fails, or for bytes that are not a record.
std::optional<std::uint64_t> record_incarnation(std::string_view bytes);

}  // namespace fintan::index
