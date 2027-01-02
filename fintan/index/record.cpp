//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/record.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

#include "fintan/schema/codec.h"
#include "fintan/segment/encoding.h"

namespace fintan::index {

namespace {

using segment::ByteReader;
using segment::ByteWriter;
using segment::FormatError;

constexpr std::string_view kMagic = "FNTR";
constexpr std::size_t kChecksum = 4;
constexpr std::size_t kMaxSchemaBytes = std::size_t{1} << 20;
constexpr std::uint64_t kLastHash = std::numeric_limits<std::uint64_t>::max();

void check(bool ok, const char* what) {
  if (!ok) throw FormatError(std::string("fintan::index record: ") + what);
}

}  // namespace

IndexRecord make_record(schema::Schema schema, std::size_t shards) {
  if (shards == 0 || shards > kMaxShards) throw std::invalid_argument("an index holds 1 to " + std::to_string(kMaxShards) + " shards");
  IndexRecord record{std::move(schema), 1, static_cast<std::uint32_t>(shards), {}, {}};
  const std::uint64_t step = kLastHash / shards;
  for (std::size_t i = 0; i < shards; ++i) {
    const std::uint64_t first = step * i;
    const std::uint64_t last = i + 1 == shards ? kLastHash : step * (i + 1) - 1;
    record.shards.push_back(ShardRange{static_cast<std::uint32_t>(i), first, last});
  }
  return record;
}

std::uint64_t id_hash(std::string_view id) {
  std::uint64_t h = 0xcbf29ce484222325ULL;
  for (const char c : id) {
    h ^= static_cast<std::uint8_t>(c);
    h *= 0x100000001b3ULL;
  }
  h ^= h >> 30;
  h *= 0xbf58476d1ce4e5b9ULL;
  h ^= h >> 27;
  h *= 0x94d049bb133111ebULL;
  h ^= h >> 31;
  return h;
}

std::size_t shard_holding(const IndexRecord& record, std::uint64_t hash) {
  const auto at = std::partition_point(record.shards.begin(), record.shards.end(), [&](const ShardRange& range) { return range.last < hash; });
  if (at == record.shards.end()) throw std::invalid_argument("a record whose shards do not cover every hash");
  return static_cast<std::size_t>(at - record.shards.begin());
}

Split split_of(const ShardRange& parent, std::uint32_t low, std::uint32_t high) {
  if (parent.first >= parent.last) throw std::invalid_argument("a shard of one hash does not split");
  const std::uint64_t middle = parent.first + (parent.last - parent.first) / 2;
  return Split{parent.shard, ShardRange{low, parent.first, middle}, ShardRange{high, middle + 1, parent.last}};
}

std::string encode_record(const IndexRecord& record) {
  ByteWriter out;
  out.raw(kMagic);
  out.u16(segment::kFileFormat);
  out.u64(record.incarnation);
  out.bytes(schema::encode(record.schema));
  out.varint(record.next_shard);
  out.varint(record.shards.size());
  for (const auto& range : record.shards) {
    out.varint(range.shard);
    out.u64(range.first);
    out.u64(range.last);
  }
  out.varint(record.splits.size());
  for (const auto& split : record.splits) {
    out.varint(split.parent);
    for (const auto* child : {&split.low, &split.high}) {
      out.varint(child->shard);
      out.u64(child->first);
      out.u64(child->last);
    }
  }
  out.u32(segment::crc32c(out.out()));
  return out.take();
}

std::optional<std::uint64_t> record_incarnation(std::string_view bytes) {
  if (bytes.size() < kMagic.size() + 2 + 8 + kChecksum || bytes.substr(0, kMagic.size()) != kMagic) return std::nullopt;
  const auto body = bytes.substr(0, bytes.size() - kChecksum);
  if (ByteReader(bytes.substr(body.size())).u32() != segment::crc32c(body)) return std::nullopt;
  ByteReader in(bytes.substr(kMagic.size(), 2 + 8));
  if (in.u16() < segment::kFileFormat) return std::nullopt;
  return in.u64();
}

IndexRecord decode_record(std::string_view bytes) {
  check(bytes.size() >= kMagic.size() + 2 + kChecksum, "too short");
  const auto body = bytes.substr(0, bytes.size() - kChecksum);
  ByteReader tail(bytes.substr(body.size()));
  check(tail.u32() == segment::crc32c(body), "checksum mismatch");
  ByteReader in(body);
  check(in.raw(kMagic.size()) == kMagic, "bad magic");
  segment::check_format("index record", in.u16());
  const auto incarnation = in.u64();
  auto schema = schema::decode(in.bytes(kMaxSchemaBytes));
  check(incarnation > 0, "incarnation 0");
  const auto next_shard = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
  const auto count = in.count(kMaxShards);
  check(count > 0, "no shards");
  IndexRecord record{std::move(schema), incarnation, next_shard, {}, {}};
  std::set<std::uint32_t> numbers;
  std::uint64_t expected = 0;
  for (std::uint64_t i = 0; i < count; ++i) {
    ShardRange range;
    range.shard = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
    range.first = in.u64();
    range.last = in.u64();
    check(range.shard < next_shard, "a shard numbered at or past the next");
    check(numbers.insert(range.shard).second, "a shard numbered twice");
    check(i == 0 || record.shards.back().last != kLastHash, "a shard past the last hash");
    check(range.first == expected && range.first <= range.last, "shards out of order, overlapping or apart");
    expected = range.last + 1;
    record.shards.push_back(range);
  }
  check(record.shards.back().last == kLastHash, "shards short of the last hash");
  const auto splits = in.count(kMaxShards);
  for (std::uint64_t i = 0; i < splits; ++i) {
    Split split;
    split.parent = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
    for (auto* child : {&split.low, &split.high}) {
      child->shard = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
      child->first = in.u64();
      child->last = in.u64();
      check(child->shard < next_shard, "a child numbered at or past the next");
      check(numbers.insert(child->shard).second, "a child numbered as another shard");
    }
    check(i == 0 || record.splits.back().parent < split.parent, "splits out of order, or a shard split twice");
    const auto parent = std::find_if(record.shards.begin(), record.shards.end(), [&](const ShardRange& range) { return range.shard == split.parent; });
    check(parent != record.shards.end(), "a split of no shard");
    check(parent->first < parent->last && split == split_of(*parent, split.low.shard, split.high.shard), "a split's children not its halves");
    record.splits.push_back(split);
  }
  in.expect_done();
  return record;
}

}  // namespace fintan::index
