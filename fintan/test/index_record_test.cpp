//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/index/record.h"
#include "fintan/schema/codec.h"
#include "fintan/segment/encoding.h"
#include "fintan/test/differential.h"

// An index's record: its shards' ranges made even, its ids hashed by the fixed hash, and its bytes sealed, refused when
// they are not a record or their shards do not cover every hash once.

using fintan::index::decode_record;
using fintan::index::encode_record;
using fintan::index::id_hash;
using fintan::index::IndexRecord;
using fintan::index::kMaxShards;
using fintan::index::make_record;
using fintan::index::shard_holding;
using fintan::index::ShardRange;
using fintan::segment::FormatError;
using fintan::test::differential::schema;

namespace {

constexpr std::uint64_t kLast = std::numeric_limits<std::uint64_t>::max();

}  // namespace

TEST(IndexRecord, MakesEvenRanges) {
  const auto one = make_record(schema(), 1);
  EXPECT_EQ(one.next_shard, 1u);
  EXPECT_EQ(one.shards, (std::vector<ShardRange>{{0, 0, kLast}}));

  const auto four = make_record(schema(), 4);
  EXPECT_EQ(four.next_shard, 4u);
  ASSERT_EQ(four.shards.size(), 4u);
  EXPECT_EQ(four.shards.front().first, 0u);
  EXPECT_EQ(four.shards.back().last, kLast);
  for (std::size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(four.shards[i].shard, i);
    if (i > 0) {
      EXPECT_EQ(four.shards[i].first, four.shards[i - 1].last + 1);
    }
    EXPECT_NEAR(static_cast<double>(four.shards[i].last - four.shards[i].first), static_cast<double>(kLast / 4), 4.0);
  }
  EXPECT_EQ(make_record(schema(), kMaxShards).shards.size(), kMaxShards);
  EXPECT_THROW(make_record(schema(), 0), std::invalid_argument);
  EXPECT_THROW(make_record(schema(), kMaxShards + 1), std::invalid_argument);
}

TEST(IndexRecord, HashesIdsByTheFixedHash) {
  EXPECT_EQ(id_hash(""), 0xf52a15e9a9b5e89bULL);
  EXPECT_EQ(id_hash("a"), 0x2c0bdbf481420f8ULL);
  EXPECT_EQ(id_hash("mail-1"), 0x2c38f02f6239f205ULL);

  const auto four = make_record(schema(), 4);
  std::vector<std::size_t> counts(4);
  for (int i = 0; i < 10000; ++i) ++counts[shard_holding(four, id_hash("d" + std::to_string(i)))];
  for (const auto count : counts) EXPECT_NEAR(static_cast<double>(count), 2500.0, 150.0);

  EXPECT_EQ(shard_holding(four, 0), 0u);
  EXPECT_EQ(shard_holding(four, four.shards[1].first), 1u);
  EXPECT_EQ(shard_holding(four, four.shards[1].first - 1), 0u);
  EXPECT_EQ(shard_holding(four, kLast), 3u);
}

TEST(IndexRecord, RoundTripsItsBytes) {
  for (const std::size_t shards : {std::size_t{1}, std::size_t{3}, kMaxShards}) {
    const auto record = make_record(schema(), shards);
    EXPECT_EQ(decode_record(encode_record(record)), record);
  }
  IndexRecord split{schema(), 12, 11, {{4, 0, 99}, {7, 100, 5000}, {8, 5001, kLast}}, {fintan::index::split_of({7, 100, 5000}, 9, 10)}};
  EXPECT_EQ(decode_record(encode_record(split)), split);
  split.incarnation = 0;  // an incarnation counts from 1
  EXPECT_THROW(decode_record(encode_record(split)), FormatError);

  const auto bytes = encode_record(make_record(schema(), 2));
  for (std::size_t at = 0; at < bytes.size(); at += 7) {
    auto changed = bytes;
    changed[at] = static_cast<char>(changed[at] ^ 0x20);
    EXPECT_THROW(decode_record(changed), FormatError) << at;
  }
  EXPECT_THROW(decode_record(bytes.substr(0, bytes.size() - 1)), FormatError);
  EXPECT_THROW(decode_record(""), FormatError);
  EXPECT_THROW(decode_record(fintan::schema::encode(schema())), FormatError);  // a schema's bytes alone are not a record
}

TEST(IndexRecord, RefusesShardsThatDoNotCoverEveryHashOnce) {
  const auto refused = [](std::uint32_t next, std::vector<ShardRange> shards) {
    EXPECT_THROW(decode_record(encode_record(IndexRecord{schema(), 1, next, std::move(shards), {}})), FormatError);
  };
  refused(1, {});                                       // none
  refused(2, {{0, 1, kLast}});                          // short of the first hash
  refused(2, {{0, 0, kLast - 1}});                      // short of the last
  refused(3, {{0, 0, 10}, {1, 12, kLast}});             // apart
  refused(3, {{0, 0, 10}, {1, 10, kLast}});             // overlapping
  refused(3, {{0, 0, 10}, {1, 11, 5}, {2, 6, kLast}});  // backwards
  refused(3, {{0, 0, kLast}, {1, 0, kLast}});           // past the last hash and round again
  refused(3, {{1, 0, 10}, {1, 11, kLast}});             // a number twice
  refused(1, {{0, 0, 10}, {1, 11, kLast}});             // a number at the next
  refused(5, {{0, 0, 10}, {7, 11, kLast}});             // a number past it
}

TEST(IndexRecord, SplitsAShardIntoItsHalves) {
  const auto split = fintan::index::split_of({3, 10, 20}, 5, 6);
  EXPECT_EQ(split, (fintan::index::Split{3, {5, 10, 15}, {6, 16, 20}}));
  EXPECT_EQ(fintan::index::split_of({0, 0, kLast}, 1, 2).high, (ShardRange{2, kLast / 2 + 1, kLast}));
  EXPECT_EQ(fintan::index::split_of({0, 7, 8}, 1, 2).low, (ShardRange{1, 7, 7}));
  EXPECT_THROW(fintan::index::split_of({0, 7, 7}, 1, 2), std::invalid_argument);
}

TEST(IndexRecord, RefusesSplitsNotOfItsShards) {
  const std::vector<ShardRange> shards{{0, 0, 99}, {1, 100, kLast}};
  const auto refused = [&](std::uint32_t next, std::vector<fintan::index::Split> splits) {
    EXPECT_THROW(decode_record(encode_record(IndexRecord{schema(), 1, next, shards, std::move(splits)})), FormatError);
  };
  const auto good = fintan::index::split_of(shards[0], 2, 3);
  EXPECT_NO_THROW(decode_record(encode_record(IndexRecord{schema(), 1, 4, shards, {good}})));
  refused(4, {fintan::index::split_of({7, 0, 99}, 2, 3)});                                           // of no shard
  refused(6, {good, fintan::index::split_of(shards[0], 4, 5)});                                      // a shard split twice
  refused(6, {fintan::index::split_of(shards[1], 4, 5), good});                                      // out of order
  refused(4, {fintan::index::Split{0, {2, 0, 40}, {3, 41, 99}}});                                    // not halves
  refused(4, {fintan::index::Split{0, {2, 50, 99}, {3, 0, 49}}});                                    // high before low
  refused(3, {fintan::index::split_of(shards[0], 1, 2)});                                            // a child numbered as a shard
  refused(3, {fintan::index::split_of(shards[0], 2, 3)});                                            // a child at the next number
  refused(4, {fintan::index::split_of(shards[0], 2, 3), fintan::index::split_of(shards[1], 2, 3)});  // children numbered twice
}
