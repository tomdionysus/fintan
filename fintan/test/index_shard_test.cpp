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
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_store.h"

// One shard over the fake store: a writer's flushes and commits, read back by a reader and compared with the
// reference index; a successor taking over; the store's faults.

using fintan::index::FlushBounds;
using fintan::index::LostLease;
using fintan::index::ShardName;
using fintan::index::ShardReader;
using fintan::index::ShardWriter;
using fintan::index::WriterLease;
using fintan::schema::Document;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace query = fintan::query;

namespace {

// The background that runs a merge at once, within the call that starts it.
fintan::test::InlineBackground at_once;

using namespace fintan::test::differential;

const ShardName kShard{"mail", 0};
const std::string kLease = "fintan/mail/0";

ShardWriter writer_on(FakeNode& node, const WriterLease& lease, FlushBounds bounds = {}) {
  return ShardWriter(node, node, node, at_once, kLease, lease, schema(), kShard, bounds);
}

Searcher reader_of(ShardReader& reader) {
  return [&reader](const query::Request& request) { return reader.search(request); };
}

// The keys of the shard's registers on the cluster.
std::vector<std::string> registers_of(const FakeCluster& cluster) {
  std::vector<std::string> keys;
  for (const auto& [key, held] : cluster.registers())
    if (key.starts_with(fintan::index::shard_prefix(kShard.index, kShard.shard))) keys.push_back(key);
  return keys;
}

}  // namespace

// New documents only, flushed in batches: no document is deleted, so every score agrees too.
TEST(ShardIndex, AnswersAsTheReferenceIndexAcrossFlushes) {
  Tally tally;
  for (std::uint64_t seed = 401; seed < 417; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeNode node(cluster, "n1");
    const auto lease = node.acquire(kLease).mine;
    ASSERT_TRUE(lease);
    auto writer = writer_on(node, *lease);
    ShardReader reader(node, node, kShard);
    ReferenceIndex reference(schema());
    const std::size_t batch = 1 + seed % 7;
    std::size_t since = 0, flushes = 0;
    for (const auto& document : generate.corpus(40)) {
      reference.put(document);
      EXPECT_TRUE(writer.put(document, 0));
      if (++since == batch) {
        writer.flush("c" + std::to_string(++flushes));
        since = 0;
      }
    }
    writer.flush("end");
    reader.refresh();
    EXPECT_EQ(reader.cursor(), "end");
    EXPECT_EQ(reader.generation(), flushes + 1);
    for (int r = 0; r < 40; ++r)
      differ(tally, reference, reader_of(reader), generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 16 * 40 / 5) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}

// Re-puts, removes and stale versions across flushes, and the writer restarted on its lease now and then: superseded
// documents stay in their segments' statistics, so all but scores agree.
TEST(ShardIndex, ReputsAndRemovesAnswerAsTheReferenceIndex) {
  Tally tally;
  for (std::uint64_t seed = 501; seed < 513; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeNode node(cluster, "n1");
    const auto lease = node.acquire(kLease).mine;
    ASSERT_TRUE(lease);
    std::optional<ShardWriter> writer(writer_on(node, *lease));
    ShardReader reader(node, node, kShard);
    ReferenceIndex reference(schema());
    std::map<std::string, std::uint64_t> versions;
    const auto pool = generate.corpus(60);
    for (int step = 0; step < 160; ++step) {
      const std::string context = "seed " + std::to_string(seed) + " step " + std::to_string(step);
      auto document = pool[generate.below(pool.size())];
      auto& version = versions[document.id];
      const bool live = reference.get(document.id).has_value();
      const auto roll = generate.below(10);
      if (roll < 6) {
        document.version = ++version;
        EXPECT_TRUE(writer->put(document, step)) << context;
        reference.put(document);
      } else if (roll < 8) {
        ++version;
        EXPECT_TRUE(writer->remove(document.id, version, step)) << context;
        reference.remove(document.id, version);
      } else if (live && version > 1) {
        // Stale: both refuse it.
        document.version = version - 1;
        EXPECT_FALSE(writer->put(document, step)) << context;
        EXPECT_EQ(reference.put(document), fintan::reference::PutOutcome::kStale) << context;
        EXPECT_FALSE(writer->remove(document.id, version - 1, step)) << context;
      }
      if (generate.chance(12)) {
        writer->flush("at " + std::to_string(step));
        if (generate.chance(25)) writer.emplace(writer_on(node, *lease));
        reader.refresh();
        for (int r = 0; r < 4; ++r) differ(tally, reference, reader_of(reader), generate.request(false), false, context + " request " + std::to_string(r));
      }
    }
    writer->flush("end");
    reader.refresh();
    for (int r = 0; r < 20; ++r)
      differ(tally, reference, reader_of(reader), generate.request(false), false, "seed " + std::to_string(seed) + " end " + std::to_string(r));
    EXPECT_EQ(registers_of(cluster).size(), 1u);
  }
  EXPECT_GT(tally.hits, 12 * 30 / 5) << tally.refused << " refused";
  EXPECT_GT(tally.refused, 0);
}

TEST(ShardIndex, ASuccessorResumesFromTheCursorAndTheOldWriterStops) {
  Generator generate(601);
  const auto documents = generate.corpus(20);
  FakeCluster cluster;
  FakeNode first(cluster, "n1"), second(cluster, "n2");
  const auto lease = first.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto old = writer_on(first, *lease);
  for (std::size_t d = 0; d < documents.size() / 2; ++d) old.put(documents[d], 0);
  old.flush("half");

  const auto successor = cluster.take_over(kLease, "n2");
  auto next = writer_on(second, successor);
  EXPECT_EQ(next.manifest().cursor, "half");
  EXPECT_EQ(next.manifest().generation, 1u);

  // The old writer has lost: it commits nothing.
  old.put(documents.back(), 1);
  const auto commits = cluster.commits();
  EXPECT_THROW(old.flush("lost"), LostLease);
  EXPECT_EQ(cluster.commits(), commits);

  ReferenceIndex reference(schema());
  for (const auto& document : documents) {
    reference.put(document);
    next.put(document, 2);  // the host replays from "half": the first half again, as replays
  }
  next.flush("all");
  EXPECT_EQ(next.manifest().generation, 2u);
  EXPECT_EQ(next.manifest().lease, successor);
  // The old writer's register is gone; only the successor's stands.
  ASSERT_EQ(registers_of(cluster).size(), 1u);
  EXPECT_EQ(registers_of(cluster)[0], fintan::index::register_key(kShard.index, kShard.shard, successor));

  ShardReader reader(first, first, kShard);
  reader.refresh();
  EXPECT_EQ(reader.cursor(), "all");
  Tally tally;
  for (int r = 0; r < 40; ++r) differ(tally, reference, reader_of(reader), generate.request(false), false, "request " + std::to_string(r));
  EXPECT_GT(tally.hits, 0);

  // A writer under a standing successor refuses to start.
  EXPECT_THROW(writer_on(first, *lease), LostLease);
}

TEST(ShardIndex, AStaleWritersLateRegisterIsIgnoredThenRemoved) {
  Generator generate(602);
  const auto documents = generate.corpus(10);
  FakeCluster cluster;
  FakeNode first(cluster, "n1"), second(cluster, "n2");
  const auto lease = first.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto old = writer_on(first, *lease);
  old.put(documents[0], 0);
  old.flush("old");
  const auto stale = cluster.registers().at(fintan::index::register_key(kShard.index, kShard.shard, *lease));

  const auto successor = cluster.take_over(kLease, "n2");
  auto next = writer_on(second, successor);
  next.put(documents[1], 0);
  next.flush("new");

  // The stale writer's register comes back, as a late put or a node past the tombstone window would bring it.
  first.commit({fintan::store::RegisterOp::put(fintan::index::register_key(kShard.index, kShard.shard, *lease), stale.value, stale.refs)});
  ASSERT_EQ(registers_of(cluster).size(), 2u);
  ShardReader reader(first, first, kShard);
  reader.refresh();
  EXPECT_EQ(reader.cursor(), "new");
  EXPECT_EQ(reader.generation(), 2u);

  next.flush("again");
  EXPECT_EQ(registers_of(cluster).size(), 1u);
}

TEST(ShardIndex, AFaultLosesNothingPending) {
  Generator generate(603);
  const auto documents = generate.corpus(12);
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  const auto lease = node.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto writer = writer_on(node, *lease);
  ReferenceIndex reference(schema());
  for (const auto& document : documents) {
    reference.put(document);
    writer.put(document, 0);
  }
  const auto pending = writer.pending();
  for (std::size_t refusals = 1; refusals <= 4; ++refusals) {
    cluster.refuse_next(refusals);
    EXPECT_THROW(writer.flush("one"), fintan::store::Unavailable) << refusals;
    cluster.refuse_next(0);
    EXPECT_EQ(writer.pending(), pending);
    EXPECT_EQ(writer.manifest().generation, 0u);
  }
  // The commit lands but its reply is lost: the flush is retried whole, and lands as the same manifest.
  cluster.lose_next_commit_reply();
  EXPECT_THROW(writer.flush("one"), fintan::store::Unavailable);
  writer.flush("one");
  EXPECT_EQ(writer.pending(), 0u);
  EXPECT_EQ(writer.manifest().generation, 1u);

  ShardReader reader(node, node, kShard);
  cluster.refuse_next(1);
  EXPECT_THROW(reader.refresh(), fintan::store::Unavailable);
  EXPECT_EQ(reader.generation(), 0u);
  reader.refresh();
  EXPECT_EQ(reader.generation(), 1u);
  Tally tally;
  for (int r = 0; r < 30; ++r) differ(tally, reference, reader_of(reader), generate.request(true), true, "request " + std::to_string(r));
  EXPECT_GT(tally.hits, 0);
}

TEST(ShardIndex, IsDueAtItsBounds) {
  Generator generate(604);
  const auto documents = generate.corpus(10);
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  const auto lease = node.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto by_count = writer_on(node, *lease, FlushBounds{3, std::size_t{1} << 20, 1000});
  EXPECT_FALSE(by_count.due(0));
  by_count.put(documents[0], 100);
  by_count.put(documents[1], 200);
  EXPECT_FALSE(by_count.due(1099));
  EXPECT_TRUE(by_count.due(1100));  // the age, from the first pending change
  by_count.put(documents[2], 300);
  EXPECT_TRUE(by_count.due(300));
  by_count.flush("c");
  EXPECT_FALSE(by_count.due(5000));

  auto by_bytes = writer_on(node, *lease, FlushBounds{1000, 1, 1000});
  by_bytes.remove("x", 1, 0);
  by_bytes.put(documents[3], 0);
  EXPECT_TRUE(by_bytes.due(0));
}

TEST(ShardIndex, AnEmptyShardAnswersNothing) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  ShardReader reader(node, node, kShard);
  reader.refresh();
  EXPECT_EQ(reader.cursor(), "");
  EXPECT_EQ(reader.generation(), 0u);
  query::Request request;
  request.query = {query::Exists{"tag"}};
  EXPECT_EQ(reader.search(request).total, 0u);
}

// An index's schema grows (an Elasticsearch mapping update): the writer takes the later schema while it runs, writing
// the new field from then on beside segments that lack it, and a successor opens under it over the earlier manifest.
TEST(ShardIndex, TakesALaterSchemaWhileItWrites) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  const auto lease = node.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto writer = writer_on(node, *lease);
  writer.put(Document{"a", 1, {{"body", std::string("red fox")}}}, 0);
  writer.flush("1");

  auto fields = schema().fields();
  fields.push_back(Field{"label", FieldType::kKeyword, true, {}, false});
  const auto later = schema().evolve(fields);
  ASSERT_EQ(later.version(), 2u);
  const Document labelled{"b", 1, {{"label", std::string("urgent")}}};
  EXPECT_THROW(writer.put(labelled, 0), std::invalid_argument);
  writer.evolve(later);
  EXPECT_EQ(writer.manifest().schema_version, 2u);
  EXPECT_TRUE(writer.put(labelled, 0));
  writer.flush("2");

  ShardReader reader(node, node, kShard);
  reader.refresh();
  query::Request request;
  request.query = {query::Exists{"label"}};
  EXPECT_EQ(reader.search(request).total, 1u);
  request.query = {query::Exists{"body"}};
  EXPECT_EQ(reader.search(request).total, 1u);

  // Neither an earlier schema nor one that changes a field is taken.
  EXPECT_THROW(writer.evolve(schema()), std::invalid_argument);
  auto changed = fields;
  changed.front().type = FieldType::kKeyword;
  EXPECT_THROW(writer.evolve(Schema(changed, 3)), std::invalid_argument);

  // A successor opens under the later schema over the manifest, and not under the earlier one.
  const auto successor = cluster.take_over(kLease, "n2");
  FakeNode second(cluster, "n2");
  EXPECT_THROW(ShardWriter(second, second, second, at_once, kLease, successor, schema(), kShard, {}), std::invalid_argument);
  ShardWriter next(second, second, second, at_once, kLease, successor, later, kShard, {});
  EXPECT_EQ(next.manifest().cursor, "2");
}
