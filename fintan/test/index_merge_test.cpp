//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/index/manifest.h"
#include "fintan/index/shard.h"
#include "fintan/reference/reference_index.h"
#include "fintan/store/store.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_store.h"

// Merging a shard (design 4): the tiered policy's choice, and a writer merging behind its writes, within its budget,
// read back as the reference index answers.

using fintan::index::choose_merge;
using fintan::index::FlushBounds;
using fintan::index::LostLease;
using fintan::index::MergePolicy;
using fintan::index::SegmentEntry;
using fintan::index::ShardName;
using fintan::index::ShardReader;
using fintan::index::ShardWriter;
using fintan::index::WriterLease;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace query = fintan::query;

namespace {

using namespace fintan::test::differential;

const ShardName kShard{"mail", 0};
const std::string kLease = "fintan/mail/0";

// Every segment in the lowest tier, merged three at a time, at once.
MergePolicy eager() { return MergePolicy{3, std::uint64_t{1} << 40, std::uint64_t{1} << 40, 30, std::uint64_t{1} << 40}; }

ShardWriter writer_on(FakeNode& node, const WriterLease& lease, MergePolicy policy, FlushBounds bounds = {}) {
  return ShardWriter(node, node, node, kLease, lease, schema(), kShard, bounds, policy);
}

Searcher reader_of(ShardReader& reader) {
  return [&reader](const query::Request& request) { return reader.search(request); };
}

SegmentEntry sized(std::uint64_t bytes, std::uint32_t documents = 10, std::uint32_t deleted = 0) {
  return SegmentEntry{{"s" + std::to_string(bytes)}, deleted ? "d" : "", documents, deleted, {}, bytes};
}

using Places = std::vector<std::size_t>;

}  // namespace

TEST(MergePolicy, MergesATierOnceItIsFull) {
  const MergePolicy policy{4, 1000, 1000000, 30, 1};
  std::vector<SegmentEntry> segments{sized(900), sized(1000), sized(10), sized(5000), sized(4000)};
  EXPECT_EQ(choose_merge(segments, policy), Places{});  // tier 0 holds three, tier 1 two
  segments.push_back(sized(999));
  EXPECT_EQ(choose_merge(segments, policy), (Places{0, 1, 2, 5}));
  segments.push_back(sized(1));
  EXPECT_EQ(choose_merge(segments, policy), (Places{0, 2, 5, 6}));  // its smallest four
  // Tier 1 full, tier 0 not: tier 1 merges.
  const std::vector<SegmentEntry> upper{sized(4000), sized(5), sized(15000), sized(3999), sized(6000), sized(4000)};
  EXPECT_EQ(choose_merge(upper, policy), (Places{0, 2, 4, 5}));
}

TEST(MergePolicy, CountsOnlyLiveBytes) {
  const MergePolicy policy{2, 1000, 1000000, 90, 1};
  // 8000 bytes, half deleted: 4000 live, tier 2 with 2 per tier, beside the 5000.
  const std::vector<SegmentEntry> segments{sized(8000, 10, 5), sized(1500), sized(5000)};
  EXPECT_EQ(choose_merge(segments, policy), (Places{0, 2}));
}

TEST(MergePolicy, KeepsAMergeUnderItsMostBytes) {
  const MergePolicy policy{3, 1, 1000, 30, 1};
  // Tier 6 (729 to 2186) is full, but no two of it fit: none of it.
  EXPECT_EQ(choose_merge({sized(800), sized(900), sized(1000)}, policy), Places{});
  // Tier 5 (243 to 728) is full: its smallest that fit.
  EXPECT_EQ(choose_merge({sized(400), sized(500), sized(600)}, policy), (Places{0, 1}));
  EXPECT_EQ(choose_merge({sized(300), sized(250), sized(260), sized(700)}, policy), (Places{0, 1, 2}));
  // A segment past the most is never merged, however many share its tier.
  EXPECT_EQ(choose_merge({sized(2000), sized(2001), sized(2002)}, policy), Places{});
}

TEST(MergePolicy, RewritesASegmentPastItsDeletedShareAlone) {
  const MergePolicy policy{10, 1000, 1000000, 30, 1};
  EXPECT_EQ(choose_merge({sized(5000, 10, 2), sized(5000, 10, 3), sized(5000, 10, 9)}, policy), Places{1});
  EXPECT_EQ(choose_merge({sized(5000, 10, 2), sized(5000, 10, 0)}, policy), Places{});
}

TEST(MergePolicy, RefusesAPolicyThatCannotMerge) {
  const std::vector<SegmentEntry> segments{sized(1)};
  EXPECT_THROW(choose_merge(segments, MergePolicy{1, 1, 1, 30, 1}), std::invalid_argument);
  EXPECT_THROW(choose_merge(segments, MergePolicy{2, 0, 1, 30, 1}), std::invalid_argument);
  EXPECT_THROW(choose_merge(segments, MergePolicy{2, 1, 0, 30, 1}), std::invalid_argument);
  EXPECT_THROW(choose_merge(segments, MergePolicy{2, 1, 1, 30, 0}), std::invalid_argument);
}

// New documents only, flushed in small batches and merged as tiers fill: no document is deleted, so scores agree.
TEST(ShardMerge, AnswersAsTheReferenceIndexAcrossMerges) {
  Tally tally;
  std::size_t merges = 0;
  for (std::uint64_t seed = 701; seed < 711; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeNode node(cluster, "n1");
    const auto lease = node.acquire(kLease);
    ASSERT_TRUE(lease);
    auto writer = writer_on(node, *lease, eager());
    ShardReader reader(node, node, kShard);
    ReferenceIndex reference(schema());
    std::size_t since = 0;
    for (const auto& document : generate.corpus(50)) {
      reference.put(document);
      EXPECT_TRUE(writer.put(document, 0));
      if (++since == 2) {
        writer.flush("c");
        since = 0;
        while (writer.merge(0)) ++merges;
        EXPECT_LT(writer.manifest().segments.size(), 3u * 4);
      }
    }
    writer.flush("end");
    while (writer.merge(0)) ++merges;
    reader.refresh();
    EXPECT_EQ(reader.cursor(), "end");
    for (const auto& entry : writer.manifest().segments) EXPECT_GT(entry.bytes, 0u);
    for (int r = 0; r < 30; ++r)
      differ(tally, reference, reader_of(reader), generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(merges, 10u * 5);
  EXPECT_GT(tally.hits, 10 * 30 / 5) << tally.refused << " refused";
}

// Re-puts and removes, merges run between them with changes pending, and the writer restarted now and then.
TEST(ShardMerge, MergesWithChangesPendingAndAnswersAsTheReferenceIndex) {
  Tally tally;
  std::size_t merges = 0;
  for (std::uint64_t seed = 801; seed < 811; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeNode node(cluster, "n1");
    const auto lease = node.acquire(kLease);
    ASSERT_TRUE(lease);
    std::optional<ShardWriter> writer(writer_on(node, *lease, eager()));
    ShardReader reader(node, node, kShard);
    ReferenceIndex reference(schema());
    std::map<std::string, std::uint64_t> versions;
    const auto pool = generate.corpus(50);
    for (int step = 0; step < 200; ++step) {
      const std::string context = "seed " + std::to_string(seed) + " step " + std::to_string(step);
      auto document = pool[generate.below(pool.size())];
      auto& version = versions[document.id];
      if (generate.below(10) < 7) {
        document.version = ++version;
        EXPECT_TRUE(writer->put(document, 0)) << context;
        reference.put(document);
      } else {
        ++version;
        EXPECT_TRUE(writer->remove(document.id, version, 0)) << context;
        reference.remove(document.id, version);
      }
      if (generate.chance(15)) writer->flush("at " + std::to_string(step));
      if (generate.chance(20) && writer->merge(0)) ++merges;
      if (generate.chance(3)) {
        writer->flush("restart " + std::to_string(step));  // a restart drops what is pending: the host replays it
        writer.emplace(writer_on(node, *lease, eager()));
      }
      if (generate.chance(10)) {
        writer->flush("read " + std::to_string(step));
        reader.refresh();
        for (int r = 0; r < 3; ++r) differ(tally, reference, reader_of(reader), generate.request(false), false, context + " request " + std::to_string(r));
      }
    }
    writer->flush("end");
    while (writer->merge(0)) ++merges;
    reader.refresh();
    for (int r = 0; r < 20; ++r)
      differ(tally, reference, reader_of(reader), generate.request(false), false, "seed " + std::to_string(seed) + " end " + std::to_string(r));
  }
  EXPECT_GT(merges, 10u * 3);
  EXPECT_GT(tally.hits, 10 * 20 / 5) << tally.refused << " refused";
}

TEST(ShardMerge, StaysBehindADueFlushAndWithinItsBudget) {
  Generator generate(901);
  const auto documents = generate.corpus(40);
  ASSERT_GE(documents.size(), 6u);
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  const auto lease = node.acquire(kLease);
  ASSERT_TRUE(lease);
  MergePolicy policy = eager();
  policy.bytes_per_second = 1000;
  auto writer = writer_on(node, *lease, policy, FlushBounds{1000, std::size_t{1} << 30, 100});
  std::size_t next = 0;
  for (int s = 0; s < 3; ++s) {
    writer.put(documents[next++], 0);
    writer.flush("c");
  }
  EXPECT_TRUE(writer.merge_due(0));
  writer.put(documents[next++], 0);
  EXPECT_TRUE(writer.due(100));
  EXPECT_FALSE(writer.merge_due(100));  // behind the due flush
  EXPECT_FALSE(writer.merge(100));
  EXPECT_TRUE(writer.merge_due(99));  // not yet due: the pending change waits
  std::uint64_t merged = 0;
  for (const auto& entry : writer.manifest().segments) merged += entry.bytes;
  const auto generation = writer.manifest().generation;
  EXPECT_TRUE(writer.merge(99));
  EXPECT_EQ(writer.manifest().generation, generation + 1);
  EXPECT_EQ(writer.manifest().cursor, "c");
  EXPECT_EQ(writer.manifest().segments.size(), 1u);
  EXPECT_EQ(writer.pending(), 1u);

  // The budget: merging those bytes at 1000 a second holds the next merge back merged milliseconds.
  writer.flush("d");
  writer.put(documents[next++], 99);
  writer.flush("e");
  ASSERT_EQ(writer.manifest().segments.size(), 3u);
  const auto after = static_cast<std::int64_t>(99 + merged);
  EXPECT_FALSE(writer.merge_due(after - 1));
  EXPECT_FALSE(writer.merge(after - 1));
  EXPECT_TRUE(writer.merge_due(after));
  EXPECT_TRUE(writer.merge(after));
  EXPECT_EQ(writer.manifest().segments.size(), 1u);
}

TEST(ShardMerge, AFaultOrALostLeaseCommitsNothing) {
  Generator generate(902);
  const auto documents = generate.corpus(40);
  ASSERT_GE(documents.size(), 12u);
  FakeCluster cluster;
  FakeNode first(cluster, "n1"), second(cluster, "n2");
  const auto lease = first.acquire(kLease);
  ASSERT_TRUE(lease);
  auto writer = writer_on(first, *lease, eager());
  ReferenceIndex reference(schema());
  for (std::size_t d = 0; d < 6; ++d) {
    reference.put(documents[d]);
    writer.put(documents[d], 0);
    if (d % 2 == 1) writer.flush("c");
  }
  const auto before = writer.manifest();
  for (std::size_t refusals = 1; refusals <= 4; ++refusals) {
    cluster.refuse_next(refusals);
    EXPECT_THROW(writer.merge(0), fintan::store::Unavailable) << refusals;
    cluster.refuse_next(0);
    EXPECT_EQ(writer.manifest(), before);
  }
  EXPECT_TRUE(writer.merge(0));
  ShardReader reader(first, first, kShard);
  reader.refresh();
  Tally tally;
  for (int r = 0; r < 30; ++r) differ(tally, reference, reader_of(reader), generate.request(true), true, "request " + std::to_string(r));
  EXPECT_GT(tally.hits, 0);

  for (std::size_t d = 6; d < 12; ++d) {
    writer.put(documents[d], 0);
    if (d % 2 == 1) writer.flush("more");
  }
  cluster.take_over(kLease, "n2");
  const auto commits = cluster.commits();
  EXPECT_THROW(writer.merge(0), LostLease);
  EXPECT_EQ(cluster.commits(), commits);
}

// A store of small objects: every segment past the bound goes as chunks the manifest names in order, read back whole by
// the reader and by a writer that takes the shard over.
TEST(ShardMerge, ChunksASegmentPastTheObjectBound) {
  constexpr std::size_t kBound = 256;
  Tally tally;
  std::size_t chunked = 0;
  for (std::uint64_t seed = 951; seed < 956; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeNode node(cluster, "n1", kBound);
    const auto lease = node.acquire(kLease);
    ASSERT_TRUE(lease);
    std::optional<ShardWriter> writer(writer_on(node, *lease, eager()));
    ReferenceIndex reference(schema());
    std::size_t since = 0;
    for (const auto& document : generate.corpus(40)) {
      reference.put(document);
      EXPECT_TRUE(writer->put(document, 0));
      if (++since == 3) {
        writer->flush("c");
        since = 0;
        while (writer->merge(0)) {
        }
      }
    }
    writer->flush("end");
    while (writer->merge(0)) {
    }
    for (const auto& entry : writer->manifest().segments) {
      std::string whole;
      for (const auto& object : entry.objects) {
        const auto bytes = node.get(object);
        ASSERT_TRUE(bytes);
        EXPECT_LE(bytes->size(), kBound);
        whole += *bytes;
      }
      EXPECT_EQ(whole.size(), entry.bytes);
      if (entry.objects.size() > 1) ++chunked;
    }
    const auto manifest = writer->manifest();
    writer.emplace(writer_on(node, *lease, eager()));
    EXPECT_EQ(writer->manifest().segments, manifest.segments);
    ShardReader reader(node, node, kShard);
    reader.refresh();
    for (int r = 0; r < 20; ++r)
      differ(tally, reference, reader_of(reader), generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(chunked, 5u);
  EXPECT_GT(tally.hits, 5 * 20 / 5) << tally.refused << " refused";
}
