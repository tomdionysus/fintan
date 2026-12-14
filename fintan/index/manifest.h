//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/segment/segment.h"

// A shard's manifest: what its writer has committed, one register per writer (design 4). Pure values and their bytes;
// the store is the caller's.
//
// The manifest's bytes, format 1, little-endian, as the segment's encoding (fintan/segment/encoding.h):
//
//   "FNTM", u16 format (1)
//   lease      bytes holder, varint epoch, zigzag since (Unix milliseconds)
//   varint the schema version, varint the generation (from 1, raised at every commit), bytes the host cursor
//   varint segment count; per segment: varint object count (from 1), bytes each object id, bytes delete bitmap id
//              (empty: none deleted), varint the segment's bytes, varint its documents, varint those deleted, varint field count, then per field: varint
//              documents, varint total length
//   u32 the CRC-32C of every byte before it

namespace fintan::index {

// The lease a writer holds its shard by: a Dagda lease (holder, epoch, claim time), or one a host's own fenced owner
// hands over in the same shape. Epochs never go back; two writers can hold one epoch until their views fold.
struct WriterLease {
  std::string holder;  // the holder's id, as bytes; not empty
  std::uint64_t epoch = 0;
  std::int64_t since_unix_ms = 0;

  bool operator==(const WriterLease&) const = default;
};

// Dagda's lease order: the higher epoch, then within an epoch the earlier claim, then the lower holder (bytewise).
// Whether a stands over b; strict, so a lease does not stand over itself.
bool stands_over(const WriterLease& a, const WriterLease& b);

// One live segment of the shard.
struct SegmentEntry {
  std::vector<std::string> objects;  // the segment's object ids: its bytes, in order, chunked past the store's bound
  std::string deletes;               // its delete bitmap's object id; empty while none of its documents is deleted
  std::uint32_t documents = 0;
  std::uint32_t deleted = 0;
  std::vector<segment::FieldStatistics> fields;  // per field of the schema, in its order; zero for a field of no terms
  std::uint64_t bytes = 0;                       // the segment's size, its objects together

  bool operator==(const SegmentEntry&) const = default;
};

struct Manifest {
  WriterLease lease;
  std::uint32_t schema_version = 0;
  std::uint64_t generation = 0;
  std::string cursor;  // the host's, opaque: where its document source resumes
  std::vector<SegmentEntry> segments;

  bool operator==(const Manifest&) const = default;
};

// The bounds a manifest's bytes are held to: an id, a holder or a cursor past them is refused either way.
inline constexpr std::size_t kMaxIdBytes = 256;
inline constexpr std::size_t kMaxCursorBytes = 4096;
inline constexpr std::size_t kMaxSegments = 100000;
inline constexpr std::size_t kMaxFields = 1000;
inline constexpr std::size_t kMaxSegmentObjects = 65536;

// Throws std::invalid_argument for a manifest past the bounds above, an empty holder, a segment of no objects or an empty object id, more deleted
// documents than documents, or a segment with documents deleted and no bitmap.
std::string encode(const Manifest& manifest);
// Throws segment::FormatError for bytes that are not a manifest of format 1, or past its bounds.
Manifest decode(std::string_view bytes);

// The objects the manifest's register names, for the collector: each segment's objects and each delete bitmap.
std::vector<std::string> refs(const Manifest& manifest);

// A shard's register key, `{prefix}{epoch}/{holder}`: the epoch as 20 decimal digits, so keys list in epoch order,
// the holder in lowercase hex. `shard_prefix` gives `{index}/{shard}/`, the prefix every register of the shard shares.
// Throws std::invalid_argument for an empty index or one holding '/', or an empty holder.
std::string shard_prefix(std::string_view index, std::uint32_t shard);
std::string register_key(std::string_view index, std::uint32_t shard, const WriterLease& lease);

// Of a shard's manifests, the one that stands: the one whose lease stands over every other's. None for none.
std::optional<std::size_t> standing(const std::vector<Manifest>& manifests);

// A segment's deleted documents as an object: "FNTD", u16 format (1), varint the segment's documents, the flags
// packed eight to a byte, document 0 in the lowest bit, unused bits zero, then u32 the CRC-32C of every byte before.
std::string encode_deletes(const std::vector<bool>& deleted);
// Throws segment::FormatError for bytes that are not a bitmap, or one for another number of documents than given.
std::vector<bool> decode_deletes(std::string_view bytes, std::uint32_t documents);

}  // namespace fintan::index
