//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/index/manifest.h"

#include <cstdio>
#include <limits>
#include <stdexcept>

#include "fintan/segment/encoding.h"

namespace fintan::index {

namespace {

using segment::ByteReader;
using segment::ByteWriter;
using segment::FormatError;

constexpr std::string_view kManifestMagic = "FNTM";
constexpr std::string_view kDeletesMagic = "FNTD";
constexpr std::uint64_t kMaxU32 = std::numeric_limits<std::uint32_t>::max();

void require(bool ok, const char* what) {
  if (!ok) throw std::invalid_argument(std::string("fintan::index: ") + what);
}

void check(bool ok, const char* what) {
  if (!ok) throw FormatError(std::string("fintan::index: ") + what);
}

// Appends the CRC-32C of everything written so far.
std::string seal(ByteWriter& out) {
  out.u32(segment::crc32c(out.out()));
  return out.take();
}

// The body of sealed bytes past their magic and format, once those and the checksum are checked.
std::string_view unseal(std::string_view bytes, std::string_view magic, std::string_view kind) {
  check(bytes.size() >= magic.size() + 2 + 4, "too short");
  const auto body = bytes.substr(0, bytes.size() - 4);
  ByteReader tail(bytes.substr(bytes.size() - 4));
  check(tail.u32() == segment::crc32c(body), "checksum mismatch");
  check(body.substr(0, magic.size()) == magic, "bad magic");
  ByteReader format(body.substr(magic.size(), 2));
  segment::check_format(kind, format.u16());
  return body.substr(magic.size() + 2);
}

}  // namespace

bool stands_over(const WriterLease& a, const WriterLease& b) {
  if (a.epoch != b.epoch) return a.epoch > b.epoch;
  if (a.since_unix_ms != b.since_unix_ms) return a.since_unix_ms < b.since_unix_ms;
  return a.holder < b.holder;
}

std::string encode(const Manifest& manifest) {
  require(!manifest.lease.holder.empty() && manifest.lease.holder.size() <= kMaxIdBytes, "the holder is empty or too long");
  require(manifest.cursor.size() <= kMaxCursorBytes, "the cursor is too long");
  require(manifest.segments.size() <= kMaxSegments, "too many segments");
  ByteWriter out;
  out.raw(kManifestMagic);
  out.u16(segment::kFileFormat);
  out.bytes(manifest.lease.holder);
  out.varint(manifest.lease.epoch);
  out.zigzag(manifest.lease.since_unix_ms);
  out.varint(manifest.schema_version);
  out.varint(manifest.generation);
  out.bytes(manifest.cursor);
  out.varint(manifest.segments.size());
  for (const auto& entry : manifest.segments) {
    require(!entry.objects.empty() && entry.objects.size() <= kMaxSegmentObjects, "a segment of no objects, or of too many");
    for (const auto& object : entry.objects) require(!object.empty() && object.size() <= kMaxIdBytes, "a segment's object id is empty or too long");
    require(entry.deletes.size() <= kMaxIdBytes, "a delete bitmap id is too long");
    require(entry.deleted <= entry.documents, "more documents deleted than held");
    require(entry.deleted == 0 || !entry.deletes.empty(), "documents deleted without a bitmap");
    require(entry.fields.size() <= kMaxFields, "too many fields");
    out.varint(entry.objects.size());
    for (const auto& object : entry.objects) out.bytes(object);
    out.bytes(entry.deletes);
    out.varint(entry.bytes);
    out.varint(entry.documents);
    out.varint(entry.deleted);
    out.varint(entry.fields.size());
    for (const auto& field : entry.fields) {
      require(field.documents <= entry.documents, "a field held by more documents than the segment's");
      out.varint(field.documents);
      out.varint(field.total_length);
    }
  }
  return seal(out);
}

Manifest decode(std::string_view bytes) {
  ByteReader in(unseal(bytes, kManifestMagic, "manifest"));
  Manifest manifest;
  manifest.lease.holder = std::string(in.bytes(kMaxIdBytes));
  check(!manifest.lease.holder.empty(), "empty holder");
  manifest.lease.epoch = in.varint();
  manifest.lease.since_unix_ms = in.zigzag();
  manifest.schema_version = static_cast<std::uint32_t>(in.count(kMaxU32));
  manifest.generation = in.varint();
  manifest.cursor = std::string(in.bytes(kMaxCursorBytes));
  const auto segments = in.count(kMaxSegments);
  for (std::uint64_t i = 0; i < segments; ++i) {
    SegmentEntry entry;
    const auto objects = in.count(kMaxSegmentObjects);
    check(objects > 0, "a segment of no objects");
    for (std::uint64_t o = 0; o < objects; ++o) {
      entry.objects.emplace_back(in.bytes(kMaxIdBytes));
      check(!entry.objects.back().empty(), "empty segment object id");
    }
    entry.deletes = std::string(in.bytes(kMaxIdBytes));
    entry.bytes = in.varint();
    entry.documents = static_cast<std::uint32_t>(in.count(kMaxU32));
    entry.deleted = static_cast<std::uint32_t>(in.count(entry.documents));
    check(entry.deleted == 0 || !entry.deletes.empty(), "documents deleted without a bitmap");
    const auto fields = in.count(kMaxFields);
    for (std::uint64_t f = 0; f < fields; ++f) {
      segment::FieldStatistics statistics;
      statistics.documents = static_cast<std::size_t>(in.count(entry.documents));
      statistics.total_length = in.varint();
      entry.fields.push_back(statistics);
    }
    manifest.segments.push_back(std::move(entry));
  }
  in.expect_done();
  return manifest;
}

std::vector<std::string> refs(const Manifest& manifest) {
  std::vector<std::string> out;
  for (const auto& entry : manifest.segments) {
    out.insert(out.end(), entry.objects.begin(), entry.objects.end());
    if (!entry.deletes.empty()) out.push_back(entry.deletes);
  }
  return out;
}

std::string shard_prefix(std::string_view index, std::uint32_t shard) {
  require(!index.empty() && index.find('/') == std::string_view::npos, "an index name is empty or holds '/'");
  return std::string(index) + "/" + std::to_string(shard) + "/";
}

std::string register_key(std::string_view index, std::uint32_t shard, const WriterLease& lease) {
  require(!lease.holder.empty(), "the holder is empty");
  char epoch[24];
  std::snprintf(epoch, sizeof epoch, "%020llu", static_cast<unsigned long long>(lease.epoch));
  auto key = shard_prefix(index, shard) + epoch + "/";
  constexpr std::string_view kHex = "0123456789abcdef";
  for (const auto c : lease.holder) {
    const auto byte = static_cast<unsigned char>(c);
    key += kHex[byte >> 4];
    key += kHex[byte & 15];
  }
  return key;
}

std::optional<std::size_t> standing(const std::vector<Manifest>& manifests) {
  std::optional<std::size_t> best;
  for (std::size_t i = 0; i < manifests.size(); ++i)
    if (!best || stands_over(manifests[i].lease, manifests[*best].lease)) best = i;
  return best;
}

std::string encode_deletes(const std::vector<bool>& deleted) {
  require(deleted.size() <= kMaxU32, "too many documents");
  ByteWriter out;
  out.raw(kDeletesMagic);
  out.u16(segment::kFileFormat);
  out.varint(deleted.size());
  std::string flags((deleted.size() + 7) / 8, '\0');
  for (std::size_t i = 0; i < deleted.size(); ++i)
    if (deleted[i]) flags[i / 8] = static_cast<char>(flags[i / 8] | (1 << (i % 8)));
  out.raw(flags);
  return seal(out);
}

std::vector<bool> decode_deletes(std::string_view bytes, std::uint32_t documents) {
  ByteReader in(unseal(bytes, kDeletesMagic, "deleted documents"));
  check(in.varint() == documents, "a bitmap for another number of documents");
  const auto flags = in.raw((static_cast<std::size_t>(documents) + 7) / 8);
  in.expect_done();
  std::vector<bool> deleted(documents);
  for (std::size_t i = 0; i < documents; ++i) deleted[i] = ((static_cast<unsigned char>(flags[i / 8]) >> (i % 8)) & 1) != 0;
  if (documents % 8 != 0) check((static_cast<unsigned char>(flags.back()) >> (documents % 8)) == 0, "unused bits set");
  return deleted;
}

}  // namespace fintan::index
