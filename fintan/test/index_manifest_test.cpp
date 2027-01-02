//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/index/manifest.h"
#include "fintan/segment/encoding.h"

// The manifest, the lease order and the delete bitmap (design 4): from the format as written in manifest.h.

using fintan::index::decode;
using fintan::index::decode_deletes;
using fintan::index::encode;
using fintan::index::encode_deletes;
using fintan::index::Manifest;
using fintan::index::refs;
using fintan::index::register_key;
using fintan::index::SegmentEntry;
using fintan::index::shard_prefix;
using fintan::index::standing;
using fintan::index::stands_over;
using fintan::index::WriterLease;
using fintan::segment::FormatError;

namespace {

Manifest sample() {
  Manifest manifest;
  manifest.lease = WriterLease{std::string("\x01\xab", 2), 7, -3};
  manifest.schema_version = 4;
  manifest.generation = 12;
  manifest.cursor = std::string("modseq\0 42", 10);
  manifest.segments.push_back(SegmentEntry{{"seg-1"}, "", 3, 0, {{3, 17}, {0, 0}}, 4100});
  manifest.segments.push_back(SegmentEntry{{"seg-2a", "seg-2b", "seg-2c"}, "del-2", 9, 2, {{8, 40}, {9, 9}}, 1u << 30});
  return manifest;
}

TEST(Manifest, RoundTrips) {
  EXPECT_EQ(decode(encode(sample())), sample());
  Manifest empty;
  empty.lease.holder = "n";
  EXPECT_EQ(decode(encode(empty)), empty);
}

TEST(Manifest, BeginsWithItsMagicAndEndsWithItsChecksum) {
  const auto bytes = encode(sample());
  ASSERT_GT(bytes.size(), 10u);
  EXPECT_EQ(bytes.substr(0, 6), std::string("FNTM\x03\x00", 6));
  const auto body = std::string_view(bytes).substr(0, bytes.size() - 4);
  const auto crc = fintan::segment::crc32c(body);
  EXPECT_EQ(bytes.substr(bytes.size() - 4),
            std::string({static_cast<char>(crc), static_cast<char>(crc >> 8), static_cast<char>(crc >> 16), static_cast<char>(crc >> 24)}));
}

TEST(Manifest, RefusesEveryTruncationAndFlippedByte) {
  const auto bytes = encode(sample());
  for (std::size_t size = 0; size < bytes.size(); ++size) EXPECT_THROW(decode(bytes.substr(0, size)), FormatError) << size;
  for (std::size_t at = 0; at < bytes.size(); ++at) {
    auto flipped = bytes;
    flipped[at] = static_cast<char>(flipped[at] ^ 0x10);
    EXPECT_THROW(decode(flipped), FormatError) << at;
  }
  EXPECT_THROW(decode(bytes + "x"), FormatError);
}

TEST(Manifest, RefusesToEncodeWhatItCouldNotDecode) {
  auto manifest = sample();
  manifest.lease.holder.clear();
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[0].objects.clear();
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[1].objects[1].clear();
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[0].objects.assign(fintan::index::kMaxSegmentObjects + 1, "o");
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[1].deleted = 10;
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[1].deletes.clear();
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.cursor.assign(fintan::index::kMaxCursorBytes + 1, 'c');
  EXPECT_THROW(encode(manifest), std::invalid_argument);
  manifest = sample();
  manifest.segments[0].objects[0].assign(fintan::index::kMaxIdBytes + 1, 'o');
  EXPECT_THROW(encode(manifest), std::invalid_argument);
}

TEST(Manifest, NamesEverySegmentObjectAndBitmap) { EXPECT_EQ(refs(sample()), (std::vector<std::string>{"seg-1", "seg-2a", "seg-2b", "seg-2c", "del-2"})); }

TEST(Lease, OrdersAsDagdaDoes) {
  const WriterLease base{"b", 5, 100};
  EXPECT_FALSE(stands_over(base, base));
  EXPECT_TRUE(stands_over(WriterLease{"z", 6, 900}, base));  // the higher epoch, whatever else
  EXPECT_FALSE(stands_over(base, WriterLease{"z", 6, 900}));
  EXPECT_TRUE(stands_over(WriterLease{"z", 5, 99}, base));  // within an epoch, the earlier claim
  EXPECT_FALSE(stands_over(WriterLease{"a", 5, 101}, base));
  EXPECT_TRUE(stands_over(WriterLease{"a", 5, 100}, base));  // then the lower holder
  EXPECT_FALSE(stands_over(WriterLease{"c", 5, 100}, base));
}

TEST(Lease, KeysListInEpochOrderUnderTheShard) {
  EXPECT_EQ(shard_prefix("mail", 3), "mail/3/");
  EXPECT_EQ(register_key("mail", 3, WriterLease{std::string("\x01\xab", 2), 7, 0}), "mail/3/00000000000000000007/01ab");
  EXPECT_LT(register_key("i", 0, WriterLease{"z", 9, 0}), register_key("i", 0, WriterLease{"a", 10, 0}));
  EXPECT_THROW(shard_prefix("", 0), std::invalid_argument);
  EXPECT_THROW(shard_prefix("a/b", 0), std::invalid_argument);
  EXPECT_THROW(register_key("i", 0, WriterLease{"", 1, 0}), std::invalid_argument);
}

TEST(Lease, TheStandingManifestIsTheGreatestLeases) {
  EXPECT_EQ(standing({}), std::nullopt);
  std::vector<Manifest> manifests(4, sample());
  manifests[0].lease = WriterLease{"a", 3, 10};
  manifests[1].lease = WriterLease{"b", 4, 20};
  manifests[2].lease = WriterLease{"c", 4, 10};  // the same epoch as [1], claimed earlier: it stands
  manifests[3].lease = WriterLease{"d", 2, 0};
  EXPECT_EQ(standing(manifests), 2u);
}

TEST(Deletes, RoundTrip) {
  for (std::size_t size : {0u, 1u, 7u, 8u, 9u, 64u, 100u}) {
    std::vector<bool> deleted(size);
    for (std::size_t i = 0; i < size; i += 3) deleted[i] = true;
    EXPECT_EQ(decode_deletes(encode_deletes(deleted), static_cast<std::uint32_t>(size)), deleted) << size;
  }
  EXPECT_EQ(encode_deletes({true, false, true}).substr(0, 8), std::string("FNTD\x03\x00\x03\x05", 8));
}

TEST(Deletes, RefusesCorruptionAndAnotherSize) {
  std::vector<bool> deleted(13);
  deleted[2] = deleted[12] = true;
  const auto bytes = encode_deletes(deleted);
  EXPECT_THROW(decode_deletes(bytes, 12), FormatError);
  for (std::size_t size = 0; size < bytes.size(); ++size) EXPECT_THROW(decode_deletes(bytes.substr(0, size), 13), FormatError) << size;
  for (std::size_t at = 0; at < bytes.size(); ++at) {
    auto flipped = bytes;
    flipped[at] = static_cast<char>(flipped[at] ^ 0x01);
    EXPECT_THROW(decode_deletes(flipped, 13), FormatError) << at;
  }
}

}  // namespace
