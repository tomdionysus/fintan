//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/index/indexes.h"
#include "fintan/index/manifest.h"
#include "fintan/index/record.h"
#include "fintan/index/shard.h"
#include "fintan/index/source.h"
#include "fintan/reference/reference_index.h"
#include "fintan/segment/encoding.h"
#include "fintan/segment/segment.h"
#include "fintan/store/store.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_source.h"
#include "fintan/test/fake_store.h"

// The indexes in one register space over the fake store: created, listed, dropped with every register under them, their
// names checked as Elasticsearch checks them, and searched through readers held within a bound; and written on demand,
// each tick pulling from a fake host's source under the index's lease.

using fintan::index::Change;
using fintan::index::Changes;
using fintan::index::Indexes;
using fintan::index::IndexesBounds;
using fintan::index::kMaxShards;
using fintan::index::ShardName;
using fintan::index::ShardReader;
using fintan::index::ShardWriter;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
using fintan::test::FakeSource;
namespace query = fintan::query;

namespace {

// The background that runs a merge at once, within the call that starts it.
fintan::test::InlineBackground at_once;

using fintan::test::differential::schema;

IndexesBounds within_bounds(std::size_t readers, std::size_t batch = 1000, std::size_t pulls = 10) {
  IndexesBounds out;
  out.readers = readers;
  out.batch = batch;
  out.pulls = pulls;
  return out;
}

// Writes documents to the index's shard 0 under a lease of its own, flushed with the cursor.
void write(FakeNode& node, const std::string& index, const std::vector<std::string>& ids, const std::string& cursor) {
  const std::string lease_name = "fintan/" + index + "/0";
  const auto lease = node.acquire(lease_name).mine;
  ASSERT_TRUE(lease);
  ShardWriter writer(node, node, node, at_once, lease_name, *lease, schema(), ShardName{index, 0}, {});
  for (const auto& id : ids) writer.put(Document{id, 1, {{"body", std::string("red fox")}}}, 0);
  writer.flush(cursor);
  node.release(lease_name, *lease);
}

// A one-shard index's cursor.
std::optional<std::string> sole(const std::optional<std::vector<std::string>>& cursors) {
  if (!cursors) return std::nullopt;
  EXPECT_EQ(cursors->size(), 1u);
  return cursors->empty() ? std::string() : cursors->front();
}

query::Request everything() {
  query::Request request;
  request.query.node = query::Bool{};
  request.size = 100;
  return request;
}

std::vector<std::string> ids_of(const std::optional<query::Results>& results) {
  std::vector<std::string> ids;
  if (results)
    for (const auto& hit : results->hits) ids.push_back(hit.id);
  return ids;
}

// A record's bytes with their closing CRC-32C made again over the rest, as a writer of any format seals them.
std::string resealed(std::string bytes) {
  fintan::segment::ByteWriter crc;
  crc.u32(fintan::segment::crc32c(std::string_view(bytes).substr(0, bytes.size() - 4)));
  bytes.replace(bytes.size() - 4, 4, crc.out());
  return bytes;
}

std::size_t registers_under(const FakeCluster& cluster, const std::string& prefix) {
  std::size_t n = 0;
  for (const auto& [key, held] : cluster.registers()) n += key.starts_with(prefix);
  return n;
}

}  // namespace

TEST(Indexes, CreatesListsAndDropsIndexes) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  EXPECT_TRUE(indexes.list().empty());
  EXPECT_TRUE(indexes.create("mail", schema()));
  EXPECT_TRUE(indexes.create("logs-2026.12", schema()));
  EXPECT_FALSE(indexes.create("mail", fintan::schema::Schema({})));
  EXPECT_EQ(indexes.list(), (std::vector<std::string>{"logs-2026.12", "mail"}));
  EXPECT_EQ(indexes.schema("mail"), schema());
  EXPECT_FALSE(indexes.schema("other"));

  write(node, "mail", {"a", "b"}, "c1");
  EXPECT_EQ(registers_under(cluster, "mail/"), 1u);
  EXPECT_TRUE(indexes.drop("mail"));
  EXPECT_FALSE(indexes.drop("mail"));
  EXPECT_EQ(registers_under(cluster, "mail/"), 0u);
  EXPECT_EQ(indexes.list(), (std::vector<std::string>{"logs-2026.12"}));
  EXPECT_FALSE(indexes.search("mail", everything()));
}

// A record of a later format this release cannot read still gives up its incarnation when dropped, as every format from 3
// on holds it as a u64 straight after the format number: the name's next creation is the one after it, so a writer of the
// later release's index knows the new one is not its own (the format 3 design, section 6).
TEST(Indexes, ARecordOfALaterFormatGivesItsIncarnationToTheNextCreation) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  auto bytes = *node.read(std::string(fintan::index::kRecordPrefix) + "mail");
  ASSERT_EQ(bytes.substr(4, 10), std::string("\x03\x00\x01\x00\x00\x00\x00\x00\x00\x00", 10));
  bytes[4] = 4;
  bytes[6] = 7;
  bytes = resealed(bytes);
  node.commit({fintan::store::RegisterOp::put(std::string(fintan::index::kRecordPrefix) + "mail", bytes, {})});

  EXPECT_TRUE(indexes.drop("mail"));
  ASSERT_TRUE(indexes.create("mail", schema()));
  const auto status = indexes.status("mail");
  ASSERT_TRUE(status);
  EXPECT_EQ(status->incarnation, 8u);
}

// A damaged record gives no incarnation: one whose incarnation no longer matches its checksum is dropped with the tombstone
// as it was, so the name's next creation does not count on from eight bytes nobody wrote.
TEST(Indexes, ADamagedRecordGivesNoIncarnationWhenDropped) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  auto bytes = *node.read(std::string(fintan::index::kRecordPrefix) + "mail");
  bytes[13] = '\xff';
  node.commit({fintan::store::RegisterOp::put(std::string(fintan::index::kRecordPrefix) + "mail", bytes, {})});

  EXPECT_TRUE(indexes.drop("mail"));
  EXPECT_EQ(node.read(std::string(fintan::index::kTombstonePrefix) + "mail"), std::optional<std::string>("0"));
}

TEST(Indexes, SearchesAnIndexsStandingManifest) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  const auto empty = indexes.search("mail", everything());
  ASSERT_TRUE(empty);
  EXPECT_EQ(empty->total, 0u);

  write(node, "mail", {"a", "b"}, "c1");
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 2u);
  write(node, "mail", {"c"}, "c2");
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 3u);  // the held reader sees the next manifest
  EXPECT_FALSE(indexes.search("other", everything()));
}

TEST(Indexes, CreatingAgainStartsEmpty) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  write(a, "mail", {"a", "b"}, "c1");
  EXPECT_EQ(ids_of(on_a.search("mail", everything())).size(), 2u);

  EXPECT_TRUE(on_b.drop("mail"));                   // another node drops it
  EXPECT_FALSE(on_a.search("mail", everything()));  // and a's reader is let go
  EXPECT_EQ(on_a.open_readers(), 0u);

  ASSERT_TRUE(on_b.create("mail", schema()));
  EXPECT_EQ(ids_of(on_a.search("mail", everything())).size(), 0u);

  // A register left under the name, as a stale writer's commit after a drop leaves one, is removed by the next create.
  write(a, "gone", {"x"}, "c1");
  ASSERT_EQ(registers_under(cluster, "gone/"), 1u);
  ASSERT_TRUE(on_a.create("gone", schema()));
  EXPECT_EQ(registers_under(cluster, "gone/"), 0u);
  EXPECT_EQ(ids_of(on_a.search("gone", everything())).size(), 0u);
}

// Each creation of a name is the next incarnation, counted on through its drops.
TEST(Indexes, CountsEachCreationOfAName) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  const auto incarnation = [&](const std::string& name) { return fintan::index::decode_record(*node.read("/index/" + name)).incarnation; };
  ASSERT_TRUE(indexes.create("mail", schema()));
  EXPECT_EQ(incarnation("mail"), 1u);
  ASSERT_TRUE(indexes.drop("mail"));
  EXPECT_EQ(*node.read("/dropped/mail"), "1");
  ASSERT_TRUE(indexes.create("mail", schema()));
  EXPECT_EQ(incarnation("mail"), 2u);
  EXPECT_FALSE(node.read("/dropped/mail"));  // the create takes the tombstone up
  ASSERT_TRUE(indexes.drop("mail"));
  EXPECT_FALSE(indexes.drop("mail"));
  ASSERT_TRUE(indexes.create("mail", schema(), 3));
  EXPECT_EQ(incarnation("mail"), 3u);
  ASSERT_TRUE(indexes.create("news", schema()));
  EXPECT_EQ(incarnation("news"), 1u);
  EXPECT_EQ(indexes.list(), (std::vector<std::string>{"mail", "news"}));
}

// A record changes only under the index's own lease, so two nodes' changes follow one another.
TEST(Indexes, ChangesARecordOnlyUnderTheIndexsLease) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  auto held = b.acquire("fintan/mail").mine;
  ASSERT_TRUE(held);
  EXPECT_THROW(on_a.create("mail", schema()), fintan::store::Unavailable);
  EXPECT_TRUE(on_a.list().empty());
  b.release("fintan/mail", *held);

  ASSERT_TRUE(on_a.create("mail", schema()));
  held = b.acquire("fintan/mail").mine;  // a let it go
  ASSERT_TRUE(held);
  EXPECT_THROW(on_a.drop("mail"), fintan::store::Unavailable);
  EXPECT_EQ(on_a.list(), (std::vector<std::string>{"mail"}));
  b.release("fintan/mail", *held);
  EXPECT_FALSE(on_a.create("mail", schema()));  // a create that finds one lets the lease go too
  EXPECT_TRUE(b.acquire("fintan/mail").mine);
}

TEST(Indexes, HoldsReadersWithinItsBound) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source, within_bounds(2));
  for (const auto* name : {"a", "b", "c"}) {
    ASSERT_TRUE(indexes.create(name, schema()));
    write(node, name, {std::string(name) + "1"}, "c1");
  }
  EXPECT_EQ(ids_of(indexes.search("a", everything())), (std::vector<std::string>{"a1"}));
  EXPECT_EQ(ids_of(indexes.search("b", everything())), (std::vector<std::string>{"b1"}));
  EXPECT_EQ(indexes.open_readers(), 2u);
  EXPECT_EQ(ids_of(indexes.search("a", everything())), (std::vector<std::string>{"a1"}));  // a is now the most recent
  EXPECT_EQ(ids_of(indexes.search("c", everything())), (std::vector<std::string>{"c1"}));  // so b is let go
  EXPECT_EQ(indexes.open_readers(), 2u);
  EXPECT_EQ(ids_of(indexes.search("b", everything())), (std::vector<std::string>{"b1"}));  // and opened again
  EXPECT_EQ(indexes.open_readers(), 2u);
  EXPECT_THROW(Indexes(node, node, node, at_once, source, within_bounds(0)), std::invalid_argument);
}

TEST(Indexes, ChecksNamesAsElasticsearchDoes) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  for (const std::string& bad : std::vector<std::string>{"",
                                                         ".",
                                                         "..",
                                                         "-a",
                                                         "_a",
                                                         "+a",
                                                         "Mail",
                                                         "a/b",
                                                         "a\\b",
                                                         "a*",
                                                         "a?",
                                                         "a\"",
                                                         "a<",
                                                         "a>",
                                                         "a|",
                                                         "a,b",
                                                         "a#",
                                                         "a:b",
                                                         "a b",
                                                         std::string("a\xff"),
                                                         std::string(256, 'a')}) {
    EXPECT_THROW(indexes.create(bad, schema()), std::invalid_argument) << bad;
    EXPECT_THROW(indexes.search(bad, everything()), std::invalid_argument) << bad;
  }
  for (const std::string& good : std::vector<std::string>{"a", ".hidden", "mail.2026-12", "a_b+c", "caf\xc3\xa9", std::string(255, 'a')})
    EXPECT_TRUE(indexes.create(good, schema())) << good;
}

TEST(Indexes, RefusesARecordNotOfItsFormat) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  node.commit({fintan::store::RegisterOp::put("/index/bad", "not a schema", {})});
  EXPECT_EQ(indexes.list(), (std::vector<std::string>{"bad"}));
  EXPECT_THROW(indexes.schema("bad"), fintan::segment::FormatError);
  EXPECT_THROW(indexes.search("bad", everything()), fintan::segment::FormatError);
  EXPECT_EQ(indexes.open_readers(), 0u);
  EXPECT_TRUE(indexes.drop("bad"));
}

// A node that meets a segment it cannot open (one of a later format, mid-upgrade) fails the search whole, with the
// segment's reason, rather than answering from the segments it can open.
TEST(Indexes, ASegmentItCannotOpenFailsTheSearchWhole) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  {
    Indexes writer(node, node, node, at_once, source);
    ASSERT_TRUE(writer.create("mail", schema()));
  }
  write(node, "mail", {"a", "b"}, "c1");
  write(node, "mail", {"c", "d"}, "c2");
  std::uint64_t incarnation = 0;
  {
    Indexes warm(node, node, node, at_once, source);
    EXPECT_EQ(ids_of(warm.search("mail", everything())).size(), 4u);
    incarnation = warm.status("mail").value().incarnation;
  }
  // The later of the two segments, made format 4 with its checksum made good.
  std::size_t latest = 0;
  cluster.rewrite([&](std::string_view id, const std::string& bytes) -> std::optional<std::string> {
    try {
      fintan::segment::Segment::open(bytes);
      latest = std::max(latest, static_cast<std::size_t>(std::stoul(std::string(id.substr(4)))));
    } catch (const fintan::segment::FormatError&) {
    }
    return std::nullopt;
  });
  ASSERT_GT(latest, 0u);
  cluster.rewrite([&](std::string_view id, const std::string& bytes) -> std::optional<std::string> {
    if (id != "obj-" + std::to_string(latest)) return std::nullopt;
    std::string out = bytes;
    out[4] = 4;
    out[5] = 0;
    fintan::segment::ByteWriter checksum;
    checksum.u32(fintan::segment::crc32c(std::string_view(out).substr(0, out.size() - 8)));
    out.replace(out.size() - 8, 4, checksum.out());
    return out;
  });
  Indexes cold(node, node, node, at_once, source);
  try {
    const auto results = cold.search("mail", everything());
    ADD_FAILURE() << "answered with " << ids_of(results).size() << " documents";
  } catch (const fintan::segment::FormatError& error) {
    EXPECT_NE(std::string(error.what()).find("format 4 is not known"), std::string::npos) << error.what();
  }
  EXPECT_THROW(cold.gather("mail", incarnation, {0}, everything().query), fintan::segment::FormatError);
}

TEST(IndexesWriting, WritesAChangedIndexFromItsSource) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  for (const auto* id : {"a", "b", "c"}) source.put("mail", id);
  indexes.changed("mail");
  auto report = indexes.tick(0);
  EXPECT_TRUE(report.unavailable.empty());
  EXPECT_TRUE(report.refused.empty());
  EXPECT_EQ(indexes.writers(), 1u);
  EXPECT_EQ(sole(indexes.committed("mail")), "");  // pending until the flush's age bound
  indexes.tick(999);
  EXPECT_EQ(sole(indexes.committed("mail")), "");
  indexes.tick(1000);
  EXPECT_EQ(sole(indexes.committed("mail")), "3");
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 3u);

  source.remove("mail", "a", 2);
  source.put("mail", "d");
  indexes.changed("mail");
  indexes.tick(1500);
  indexes.tick(2500);
  EXPECT_EQ(sole(indexes.committed("mail")), "5");
  auto ids = ids_of(indexes.search("mail", everything()));
  std::sort(ids.begin(), ids.end());
  EXPECT_EQ(ids, (std::vector<std::string>{"b", "c", "d"}));
  ASSERT_FALSE(source.asked.empty());
  EXPECT_EQ(source.asked.back(), (std::pair<std::string, std::string>{"mail", "3"}));
  EXPECT_FALSE(sole(indexes.committed("other")));
}

TEST(IndexesWriting, CommitsACursorPastAnotherShardsChanges) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema(), 2));
  source.put("mail", "a");  // one shard's: the other pulls it and passes it
  indexes.changed("mail");
  indexes.tick(0);
  indexes.tick(1000);
  EXPECT_EQ(indexes.committed("mail"), (std::vector<std::string>{"1", "1"}));

  // Each later change, once it is the flush's age, is acknowledged by both shards, whichever holds it.
  for (const auto* id : {"b", "c", "d", "e"}) {
    source.put("mail", id);
    indexes.changed("mail");
  }
  indexes.tick(1500);
  indexes.tick(2499);
  EXPECT_NE(indexes.committed("mail"), (std::vector<std::string>{"5", "5"}));
  indexes.tick(2500);
  EXPECT_EQ(indexes.committed("mail"), (std::vector<std::string>{"5", "5"}));
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 5u);
}

// Two nodes each searching two of an index's four shards give the one search's answer, at the manifests they gathered
// from.
TEST(IndexesScattered, SharesOfTheShardsMakeTheWholeAnswer) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema(), 4));
  for (int i = 0; i < 40; ++i) source.put("mail", "d" + std::to_string(i));
  on_a.changed("mail");
  on_a.tick(0);
  on_a.tick(1000);

  query::Request request;
  request.query.node = query::Match{"body", "fox"};
  request.from = 3;
  request.size = 20;
  auto first = on_a.gather("mail", 1, {0, 2}, request.query);
  const auto second = on_b.gather("mail", 1, {1, 3, 9}, request.query);
  ASSERT_TRUE(first && second);
  EXPECT_TRUE(first->missing.empty());
  EXPECT_EQ(first->read.size(), 2u);
  EXPECT_EQ(second->missing, (std::vector<std::uint32_t>{9}));
  auto sums = first->statistics;
  sums.add(second->statistics);
  auto from_a = on_a.share("mail", 1, first->read, sums, request);
  auto from_b = on_b.share("mail", 1, second->read, sums, request);
  ASSERT_TRUE(from_a && from_b);
  EXPECT_TRUE(from_a->missing.empty() && from_b->missing.empty());
  EXPECT_LT(from_a->share.total, 40u);
  const auto merged = fintan::segment::merge({from_a->share, from_b->share}, request);
  const auto whole = on_a.search("mail", request);
  ASSERT_TRUE(whole);
  EXPECT_EQ(merged.total, 40u);
  EXPECT_EQ(ids_of(merged), ids_of(whole));
  ASSERT_EQ(merged.hits.size(), 20u);
  EXPECT_EQ(merged.hits.front().score, whole->hits.front().score);
}

TEST(IndexesScattered, AShardPastItsManifestHasNoShare) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  EXPECT_FALSE(on_a.gather("other", 1, {0}, everything().query));
  EXPECT_FALSE(on_a.gather("mail", 2, {0}, everything().query));  // another incarnation
  EXPECT_FALSE(on_a.share("mail", 2, {{0, 0}}, {}, everything()));
  write(a, "mail", {"a", "b"}, "c1");
  const auto before = on_a.gather("mail", 1, {0}, everything().query);
  ASSERT_TRUE(before);
  write(b, "mail", {"c"}, "c2");

  // The reader that gathered still holds that manifest; another node's, opened now, holds the later one.
  const auto held = on_a.share("mail", 1, before->read, before->statistics, everything());
  ASSERT_TRUE(held);
  EXPECT_TRUE(held->missing.empty());
  EXPECT_EQ(held->share.total, 2u);
  const auto moved = on_b.share("mail", 1, before->read, before->statistics, everything());
  ASSERT_TRUE(moved);
  EXPECT_EQ(moved->missing, (std::vector<std::uint32_t>{0}));
  EXPECT_EQ(moved->share.total, 0u);

  // A node whose reader is behind the manifest asked for takes the later one first.
  const auto after = on_b.gather("mail", 1, {0}, everything().query);
  ASSERT_TRUE(after);
  const auto caught_up = on_a.share("mail", 1, after->read, after->statistics, everything());
  ASSERT_TRUE(caught_up);
  EXPECT_EQ(caught_up->share.total, 3u);
}

TEST(IndexesWriting, PullsInBatchesWithinATick) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  IndexesBounds bounds;
  bounds.batch = 2;
  bounds.pulls = 2;
  Indexes indexes(node, node, node, at_once, source, bounds);
  ASSERT_TRUE(indexes.create("mail", schema()));
  for (int i = 0; i < 7; ++i) source.put("mail", "d" + std::to_string(i));
  indexes.changed("mail");
  indexes.tick(0);
  EXPECT_EQ(source.asked.size(), 2u);  // two pulls of two: more wait
  indexes.tick(1);
  EXPECT_EQ(source.asked.size(), 4u);  // four more pulled, and the last pull short: caught up
  indexes.tick(2);
  EXPECT_EQ(source.asked.size(), 4u);
  indexes.tick(1000);
  EXPECT_EQ(sole(indexes.committed("mail")), "7");
  EXPECT_THROW(Indexes(node, node, node, at_once, source, within_bounds(1, 0, 1)), std::invalid_argument);
  EXPECT_THROW(Indexes(node, node, node, at_once, source, within_bounds(1, 1, 0)), std::invalid_argument);
}

TEST(IndexesWriting, LetsAnIdleWritersLeaseGo) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes indexes(a, a, a, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "x");
  indexes.changed("mail");
  indexes.tick(0);
  indexes.tick(1000);  // flushed
  EXPECT_FALSE(b.acquire("fintan/mail/0").mine);
  indexes.tick(60999);
  EXPECT_EQ(indexes.writers(), 1u);
  indexes.tick(61000);
  EXPECT_EQ(indexes.writers(), 0u);
  const auto lease = b.acquire("fintan/mail/0").mine;
  ASSERT_TRUE(lease);
  b.release("fintan/mail/0", *lease);
}

TEST(IndexesWriting, CatchesUpFromTheStandingCursorOnAnotherNode) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  for (const auto* id : {"a", "b", "c"}) source.put("mail", id);
  on_a.changed("mail");
  on_a.tick(0);
  on_a.tick(1000);
  on_a.tick(61000);  // idle: a lets the lease go
  ASSERT_EQ(on_a.writers(), 0u);

  source.put("mail", "d");
  source.put("mail", "e");
  on_b.changed("mail");
  on_b.tick(70000);
  ASSERT_FALSE(source.asked.empty());
  EXPECT_EQ(source.asked.back(), (std::pair<std::string, std::string>{"mail", "3"}));
  on_b.tick(71000);
  EXPECT_EQ(sole(on_b.committed("mail")), "5");
  EXPECT_EQ(ids_of(on_a.search("mail", everything())).size(), 5u);
}

TEST(IndexesWriting, LeavesAnIndexToTheNodeHoldingItsLease) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "x");
  on_a.changed("mail");
  on_a.tick(0);
  on_b.changed("mail");
  on_b.tick(0);
  EXPECT_EQ(on_a.writers(), 1u);
  EXPECT_EQ(on_b.writers(), 0u);
  EXPECT_EQ(source.asked.size(), 1u);
  on_b.changed("nothing");  // an index no node sees opens no writer
  on_b.tick(1);
  EXPECT_EQ(on_b.writers(), 0u);
}

TEST(IndexesWriting, ADroppedIndexsWriterCommitsNothingBack) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "x");
  on_a.changed("mail");
  on_a.tick(0);
  ASSERT_TRUE(on_b.drop("mail"));
  on_a.tick(1000);  // due, but its index is gone
  EXPECT_EQ(on_a.writers(), 0u);
  EXPECT_EQ(registers_under(cluster, "mail/"), 0u);
  const auto lease = b.acquire("fintan/mail/0").mine;  // and a let the lease go
  ASSERT_TRUE(lease);
}

// Dropped and made again alike between two ticks: the record's bytes differ only by the incarnation, and the earlier
// index's writer commits nothing into the new one.
TEST(IndexesWriting, AWriterOfAnIndexMadeAgainCommitsNothingBack) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "x");
  on_a.changed("mail");
  on_a.tick(0);
  ASSERT_TRUE(on_b.drop("mail"));
  ASSERT_TRUE(on_b.create("mail", schema()));
  on_a.tick(1000);  // due, but its index is another
  EXPECT_EQ(on_a.writers(), 0u);
  EXPECT_EQ(registers_under(cluster, "mail/"), 0u);
  EXPECT_EQ(sole(on_b.committed("mail")), "");
  EXPECT_TRUE(ids_of(on_b.search("mail", everything())).empty());
}

// The same when the earlier index's record was damaged before its drop, so gives the drop no incarnation: the name's
// count stands beside the record, not in it, so the new index is the next incarnation all the same, and the earlier
// index's writer, at 1, commits nothing into it.
TEST(IndexesWriting, AWriterOfAnIndexMadeAgainPastADamagedRecordCommitsNothingBack) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "x");
  on_a.changed("mail");
  on_a.tick(0);
  const std::string record_at = std::string(fintan::index::kRecordPrefix) + "mail";
  auto damaged = *b.read(record_at);
  damaged[13] = '\xff';
  b.commit({fintan::store::RegisterOp::put(record_at, damaged, {})});
  ASSERT_TRUE(on_b.drop("mail"));
  ASSERT_TRUE(on_b.create("mail", schema()));
  EXPECT_EQ(fintan::index::decode_record(*b.read(record_at)).incarnation, 2u);
  on_a.tick(1000);  // due, but its index is another
  EXPECT_EQ(on_a.writers(), 0u);
  EXPECT_EQ(registers_under(cluster, "mail/"), 0u);
  EXPECT_EQ(sole(on_b.committed("mail")), "");
  EXPECT_TRUE(ids_of(on_b.search("mail", everything())).empty());
}

TEST(IndexesWriting, ReportsAndPassesARefusedDocument) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  source.put("mail", "bad", 1, "nope");
  source.put("mail", "c");
  indexes.changed("mail");
  const auto report = indexes.tick(0);
  ASSERT_EQ(report.refused.size(), 1u);
  EXPECT_EQ(report.refused[0].index, "mail");
  EXPECT_EQ(report.refused[0].id, "bad");
  EXPECT_FALSE(report.refused[0].why.empty());
  indexes.tick(1000);
  EXPECT_EQ(sole(indexes.committed("mail")), "3");
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 2u);
}

TEST(IndexesWriting, RetriesWhatTheStoreOrSourceDidNotAnswer) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  source.put("mail", "b");

  cluster.refuse_next(1);  // the record read as the writer opens
  indexes.changed("mail");
  EXPECT_EQ(indexes.tick(0).unavailable, (std::vector<std::string>{"mail"}));
  EXPECT_EQ(indexes.writers(), 0u);

  source.refusals = 1;  // the pull
  EXPECT_EQ(indexes.tick(1).unavailable, (std::vector<std::string>{"mail"}));
  EXPECT_EQ(indexes.writers(), 1u);
  EXPECT_TRUE(indexes.tick(2).unavailable.empty());

  cluster.refuse_next(1);  // the record read before the flush
  EXPECT_EQ(indexes.tick(1002).unavailable, (std::vector<std::string>{"mail"}));
  EXPECT_EQ(sole(indexes.committed("mail")), "");
  EXPECT_TRUE(indexes.tick(1003).unavailable.empty());
  EXPECT_EQ(sole(indexes.committed("mail")), "2");
}

TEST(IndexesWriting, ALostLeaseLetsTheWriterGo) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  indexes.changed("mail");
  indexes.tick(0);
  cluster.take_over("fintan/mail/0", "n2");
  const auto report = indexes.tick(1000);
  EXPECT_TRUE(report.unavailable.empty());
  EXPECT_EQ(indexes.writers(), 0u);
  EXPECT_EQ(sole(indexes.committed("mail")), "");
}

// A sharded index answers every request as one index of the same documents does: one search over every shard's segments.
TEST(IndexesSharding, AnswersAsTheReferenceIndex) {
  using fintan::test::differential::differ;
  using fintan::test::differential::Generator;
  using fintan::test::differential::Tally;
  Tally tally;
  for (std::uint64_t seed = 801; seed < 809; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeSource source;
    FakeNode node(cluster, "n1");
    Indexes indexes(node, node, node, at_once, source);
    ASSERT_TRUE(indexes.create("mail", schema(), 1 + seed % 5));
    fintan::reference::ReferenceIndex reference(schema());
    for (const auto& document : generate.corpus(60)) {
      reference.put(document);
      source.changes["mail"].push_back(Change{document.id, document.version, document});
    }
    indexes.changed("mail");
    indexes.tick(0);
    indexes.tick(1000);
    const auto cursors = indexes.committed("mail");
    ASSERT_TRUE(cursors);
    EXPECT_EQ(cursors->size(), 1 + seed % 5);
    for (const auto& cursor : *cursors) EXPECT_EQ(cursor, std::to_string(source.changes["mail"].size()));
    const auto search = [&](const query::Request& request) { return *indexes.search("mail", request); };
    for (int r = 0; r < 40; ++r)
      differ(tally, reference, search, generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 8 * 40 / 5) << tally.refused << " refused";
}

TEST(IndexesSharding, KeepsEachShardsOwnIds) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema(), 4));
  for (int i = 0; i < 200; ++i) source.put("mail", "m" + std::to_string(i));
  source.remove("mail", "m7", 2);
  indexes.changed("mail");
  indexes.tick(0);
  EXPECT_EQ(indexes.writers(), 4u);
  indexes.tick(1000);
  const auto record = fintan::index::decode_record(*node.read("/index/mail"));
  std::size_t total = 0;
  for (const auto& range : record.shards) {
    ShardReader reader(node, node, ShardName{"mail", range.shard});
    reader.refresh();
    const auto ids = ids_of(reader.search(everything()));
    EXPECT_GT(ids.size(), 20u) << range.shard;
    for (const auto& id : ids) EXPECT_EQ(fintan::index::shard_holding(record, fintan::index::id_hash(id)), range.shard) << id;
    total += ids.size();
    EXPECT_EQ(registers_under(cluster, "mail/" + std::to_string(range.shard) + "/"), 1u);
  }
  EXPECT_EQ(total, 199u);
  EXPECT_EQ(ids_of(indexes.search("mail", everything())).size(), 100u);  // the request's window
  EXPECT_EQ(indexes.search("mail", everything())->total, 199u);
}

TEST(IndexesSharding, RefusesAShardCountItCannotHold) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  EXPECT_THROW(indexes.create("mail", schema(), 0), std::invalid_argument);
  EXPECT_THROW(indexes.create("mail", schema(), kMaxShards + 1), std::invalid_argument);
  EXPECT_TRUE(indexes.list().empty());
  EXPECT_TRUE(indexes.create("mail", schema(), kMaxShards));
  EXPECT_EQ(indexes.committed("mail")->size(), kMaxShards);
}

TEST(IndexesSharding, TakesEachShardsLeaseOnItsOwn) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema(), 3));
  for (int i = 0; i < 30; ++i) source.put("mail", "m" + std::to_string(i));
  const auto held = b.acquire("fintan/mail/1").mine;  // b holds shard 1's lease, as its writer would
  ASSERT_TRUE(held);
  on_a.changed("mail");
  on_a.tick(0);
  EXPECT_EQ(on_a.writers(), 2u);
  on_a.tick(1000);
  EXPECT_EQ(*on_a.committed("mail"), (std::vector<std::string>{"30", "", "30"}));
  b.release("fintan/mail/1", *held);

  on_b.changed("mail");
  on_b.tick(2000);
  EXPECT_EQ(on_b.writers(), 1u);  // a holds the other two
  on_b.tick(3000);
  EXPECT_EQ(*on_b.committed("mail"), (std::vector<std::string>{"30", "30", "30"}));
  EXPECT_EQ(on_a.search("mail", everything())->total, 30u);

  cluster.take_over("fintan/mail/0", "n2");  // a loses one shard's lease: only that writer goes, at its next commit
  for (int i = 0; i < 30; ++i) source.put("mail", "late" + std::to_string(i));
  on_a.changed("mail");
  on_a.tick(4000);
  EXPECT_EQ(on_a.writers(), 2u);
  on_a.tick(5000);
  EXPECT_EQ(on_a.writers(), 1u);
  EXPECT_EQ(*on_a.committed("mail"), (std::vector<std::string>{"30", "30", "60"}));
}

namespace {

IndexesBounds splitting_at(std::uint64_t documents, std::size_t batch = 1000, std::size_t pulls = 10) {
  auto out = within_bounds(256, batch, pulls);
  out.split_documents = documents;
  return out;
}

fintan::index::IndexRecord record_of(FakeNode& node, const std::string& index) { return fintan::index::decode_record(*node.read("/index/" + index)); }

}  // namespace

// A shard past its bound splits in two, and its halves again, until each holds fewer: every answer is the reference
// index's, the parent's registers go with it, and every shard's cursor is the source's.
TEST(IndexesSplitting, SplitsAShardPastItsBound) {
  using fintan::test::differential::differ;
  using fintan::test::differential::Generator;
  using fintan::test::differential::Tally;
  Tally tally;
  for (std::uint64_t seed = 901; seed < 907; ++seed) {
    Generator generate(seed);
    FakeCluster cluster;
    FakeSource source;
    FakeNode node(cluster, "n1");
    Indexes indexes(node, node, node, at_once, source, splitting_at(25));
    ASSERT_TRUE(indexes.create("mail", schema()));
    fintan::reference::ReferenceIndex reference(schema());
    for (const auto& document : generate.corpus(120)) {
      reference.put(document);
      source.changes["mail"].push_back(Change{document.id, document.version, document});
    }
    indexes.changed("mail");
    for (std::int64_t t = 0; t <= 6000; t += 1000) indexes.tick(t);
    const auto record = record_of(node, "mail");
    EXPECT_TRUE(record.splits.empty());
    EXPECT_GE(record.shards.size(), 3u);
    EXPECT_EQ(registers_under(cluster, "mail/0/"), 0u);
    for (const auto& range : record.shards) {
      EXPECT_NE(range.shard, 0u);
      ShardReader reader(node, node, ShardName{"mail", range.shard});
      reader.refresh();
      EXPECT_LT(reader.search(everything()).total, 25u) << range.shard;
    }
    const auto cursors = indexes.committed("mail");
    ASSERT_TRUE(cursors);
    for (const auto& cursor : *cursors) EXPECT_EQ(cursor, std::to_string(source.changes["mail"].size()));
    EXPECT_EQ(indexes.writers(), record.shards.size());
    const auto search = [&](const query::Request& request) { return *indexes.search("mail", request); };
    for (int r = 0; r < 40; ++r)
      differ(tally, reference, search, generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 6 * 40 / 5) << tally.refused << " refused";
}

// While a split is built, readers and committed see the parent alone, and nothing searchable or committed goes back.
TEST(IndexesSplitting, KeepsAnsweringWhileAShardSplits) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source, splitting_at(40, 10, 1));
  ASSERT_TRUE(indexes.create("mail", schema()));
  for (int i = 0; i < 60; ++i) source.put("mail", "m" + std::to_string(i));
  indexes.changed("mail");
  std::size_t searchable = 0;
  std::size_t built = 0;  // ticks seen with a split building
  for (std::int64_t t = 0; t <= 20000; t += 1000) {
    indexes.tick(t);
    const auto record = record_of(node, "mail");
    const auto total = indexes.search("mail", everything())->total;
    EXPECT_GE(total, searchable) << t;
    searchable = total;
    if (record.splits.empty()) continue;
    ++built;
    EXPECT_EQ(record.shards.size(), 1u);
    EXPECT_EQ(indexes.status("mail")->splits, record.splits);
    EXPECT_EQ(indexes.committed("mail")->size(), 1u);
    EXPECT_EQ(indexes.writers(), 1u);
  }
  EXPECT_GE(built, 2u);
  const auto record = record_of(node, "mail");
  EXPECT_EQ(record.shards.size(), 2u);
  EXPECT_EQ(record.shards[0].shard, 1u);
  EXPECT_EQ(record.shards[1].shard, 2u);
  EXPECT_EQ(*indexes.committed("mail"), (std::vector<std::string>{"60", "60"}));
  EXPECT_EQ(searchable, 60u);
  EXPECT_EQ(registers_under(cluster, "mail/0/"), 0u);
}

// A split whose child's lease is lost is let go; the parent's writer removes it, its children's registers too, and splits
// again under numbers never used.
TEST(IndexesSplitting, ALostChildLeaseAbandonsTheSplit) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source, splitting_at(40, 10, 1));
  ASSERT_TRUE(indexes.create("mail", schema()));
  for (int i = 0; i < 60; ++i) source.put("mail", "m" + std::to_string(i));
  indexes.changed("mail");
  std::int64_t t = 0;
  for (; t <= 20000 && record_of(node, "mail").splits.empty(); t += 1000) indexes.tick(t);
  ASSERT_EQ(record_of(node, "mail").splits.size(), 1u);
  cluster.take_over("fintan/mail/1", "n2");
  for (; t <= 40000; t += 1000) indexes.tick(t);
  const auto record = record_of(node, "mail");
  EXPECT_TRUE(record.splits.empty());
  ASSERT_EQ(record.shards.size(), 2u);
  EXPECT_EQ(record.shards[0].shard, 3u);
  EXPECT_EQ(record.shards[1].shard, 4u);
  EXPECT_EQ(record.next_shard, 5u);
  EXPECT_EQ(registers_under(cluster, "mail/0/"), 0u);
  EXPECT_EQ(registers_under(cluster, "mail/1/"), 0u);
  EXPECT_EQ(registers_under(cluster, "mail/2/"), 0u);
  EXPECT_EQ(*indexes.committed("mail"), (std::vector<std::string>{"60", "60"}));
  EXPECT_EQ(indexes.search("mail", everything())->total, 60u);
}

// A record not of its format is reported, and the tick goes on with the other indexes.
TEST(IndexesWriting, ReportsAnIndexWhoseRecordIsNotOfItsFormat) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  node.commit({fintan::store::RegisterOp::put("/index/bad", "not a record", {})});
  source.put("mail", "a");
  source.put("bad", "b");
  indexes.changed("bad");
  indexes.changed("mail");
  auto report = indexes.tick(0);
  EXPECT_EQ(report.unreadable, (std::vector<std::string>{"bad"}));
  EXPECT_TRUE(report.unavailable.empty());
  EXPECT_EQ(indexes.writers(), 1u);
  report = indexes.tick(1000);
  EXPECT_TRUE(report.unreadable.empty());  // passed until the host says it changed again
  EXPECT_EQ(sole(indexes.committed("mail")), "1");

  node.commit({fintan::store::RegisterOp::put("/index/mail", "not a record either", {})});
  source.put("mail", "c");
  indexes.changed("mail");
  report = indexes.tick(2000);
  EXPECT_EQ(report.unreadable, (std::vector<std::string>{"mail"}));
  EXPECT_EQ(indexes.writers(), 0u);
}

// A shard whose manifest names segments the store does not return is asked again, not given up: its holders may be
// away. Until they return it is unavailable, to its writer and to search, and it is neither unreadable nor rebuilt within
// missing_ms; back, its segments are the writer's again.
TEST(IndexesWriting, AShardWhoseSegmentsAreAwayIsAskedAgain) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "a");
  source.put("mail", "b");
  on_a.changed("mail");
  on_a.tick(0);
  on_a.tick(1000);
  ASSERT_EQ(sole(on_a.committed("mail")), "2");

  cluster.take_over("fintan/mail/0", "n2");
  cluster.hide_objects();
  const auto bound = IndexesBounds{}.missing_ms;
  for (const std::int64_t now : {std::int64_t{2000}, 2000 + bound - 1}) {
    on_b.changed("mail");
    const auto report = on_b.tick(now);
    EXPECT_EQ(report.unavailable, (std::vector<std::string>{"mail"})) << now;
    EXPECT_TRUE(report.unreadable.empty()) << now;
    EXPECT_TRUE(report.rebuilt.empty()) << now;
    EXPECT_EQ(on_b.writers(), 0u) << now;
    EXPECT_THROW(on_b.search("mail", everything()), fintan::store::Unavailable) << now;
  }

  cluster.bring_back_objects();
  const auto report = on_b.tick(2000 + bound + IndexesBounds{}.missing_retry_max_ms);  // asked again unprompted, its wait out
  EXPECT_TRUE(report.unavailable.empty());
  EXPECT_TRUE(report.rebuilt.empty());
  EXPECT_EQ(on_b.writers(), 1u);
  EXPECT_EQ(on_b.search("mail", everything())->total, 2u);
}

// A shard whose segments stay away past missing_ms is rebuilt from the source's first change, and the tick says so: its
// holders stayed unheard. Its first commit stands over the manifest that named them, and search finds every document.
TEST(IndexesWriting, AShardWhoseSegmentsStayAwayIsRebuilt) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "a");
  source.put("mail", "b");
  on_a.changed("mail");
  on_a.tick(0);
  on_a.tick(1000);
  ASSERT_EQ(sole(on_a.committed("mail")), "2");

  cluster.take_over("fintan/mail/0", "n2");
  cluster.hide_objects();
  const auto bound = IndexesBounds{}.missing_ms;
  on_b.changed("mail");
  EXPECT_EQ(on_b.tick(2000).unavailable, (std::vector<std::string>{"mail"}));
  const auto report = on_b.tick(2000 + bound);
  EXPECT_TRUE(report.unavailable.empty());
  ASSERT_EQ(report.rebuilt.size(), 1u);
  EXPECT_EQ(report.rebuilt[0].index, "mail");
  EXPECT_EQ(report.rebuilt[0].shard, 0u);
  EXPECT_EQ(on_b.writers(), 1u);
  source.put("mail", "c");
  on_b.changed("mail");
  on_b.tick(3000 + bound);
  on_b.tick(4000 + bound);
  EXPECT_EQ(sole(on_b.committed("mail")), "3");
  EXPECT_EQ(on_b.search("mail", everything())->total, 3u);
}

// A shard whose segments are away is asked again first missing_retry_ms after it was found so, the wait doubling at each
// answer alike up to missing_retry_max_ms; within its wait it is not asked, and stays unavailable.
TEST(IndexesWriting, AShardWhoseSegmentsAreAwayIsAskedOnABackoff) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  IndexesBounds bounds;
  bounds.missing_retry_ms = 1000;
  bounds.missing_retry_max_ms = 3000;
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source, bounds);
  ASSERT_TRUE(on_a.create("mail", schema()));
  source.put("mail", "a");
  on_a.changed("mail");
  on_a.tick(0);
  on_a.tick(1000);
  ASSERT_EQ(sole(on_a.committed("mail")), "1");

  cluster.take_over("fintan/mail/0", "n2");
  cluster.hide_objects();
  on_b.changed("mail");
  for (const std::int64_t now : std::vector<std::int64_t>{2000, 3000, 5000}) {  // waits of 1000, 2000, then 3000 (not 4000)
    EXPECT_EQ(on_b.tick(now).unavailable, (std::vector<std::string>{"mail"})) << now;
  }
  cluster.bring_back_objects();
  EXPECT_EQ(on_b.tick(7999).unavailable, (std::vector<std::string>{"mail"}));  // within its wait: not asked
  EXPECT_EQ(on_b.writers(), 0u);
  EXPECT_TRUE(on_b.tick(8000).unavailable.empty());
  EXPECT_EQ(on_b.writers(), 1u);
  EXPECT_EQ(on_b.search("mail", everything())->total, 1u);
}

// A running writer's merge that meets an input the store does not return lets the shard go, to be opened again as any
// shard whose objects are missing: unavailable on the backoff, then rebuilt once missing_ms has passed.
TEST(IndexesWriting, AMergeWhoseInputIsAwayIsAskedAgainThenRebuilt) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  auto bounds = within_bounds(256);
  bounds.merge.segments_per_tier = 2;
  fintan::test::HeldBackground background;
  Indexes indexes(node, node, node, background, source, bounds);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  indexes.changed("mail");
  indexes.tick(0);
  indexes.tick(1000);
  source.put("mail", "b");
  indexes.changed("mail");
  indexes.tick(2000);
  indexes.tick(3000);  // the second flush, and the merge it owes started
  ASSERT_EQ(background.held(), 1u);

  cluster.hide_objects();
  EXPECT_EQ(background.run_all(), 1u);  // the merge reads its inputs, and the store returns none
  auto report = indexes.tick(4000);
  EXPECT_EQ(report.unavailable, (std::vector<std::string>{"mail"}));
  EXPECT_TRUE(report.rebuilt.empty());
  EXPECT_EQ(indexes.writers(), 0u);
  report = indexes.tick(5000);
  EXPECT_EQ(report.unavailable, (std::vector<std::string>{"mail"}));
  EXPECT_TRUE(report.rebuilt.empty());

  report = indexes.tick(4000 + bounds.missing_ms);
  ASSERT_EQ(report.rebuilt.size(), 1u);
  EXPECT_EQ(report.rebuilt[0].index, "mail");
  EXPECT_EQ(indexes.writers(), 1u);
  indexes.tick(5000 + bounds.missing_ms);
  EXPECT_EQ(indexes.search("mail", everything())->total, 2u);
}

// An index's status: each shard's standing manifest and this node's writer, summed; the host's cursor past a shard's is
// its lag.
TEST(IndexesStatus, CountsEachShardsDocumentsSegmentsAndBytes) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a, a, at_once, source);
  Indexes on_b(b, b, b, at_once, source);
  EXPECT_FALSE(on_a.status("mail"));
  ASSERT_TRUE(on_a.create("mail", schema(), 2));
  for (int i = 0; i < 30; ++i) source.put("mail", "m" + std::to_string(i));
  source.remove("mail", "m7", 2);
  on_a.changed("mail");
  on_a.tick(0);
  auto status = on_a.status("mail");
  ASSERT_TRUE(status);
  EXPECT_EQ(status->incarnation, 1u);
  ASSERT_EQ(status->shards.size(), 2u);
  std::size_t pending = 0;
  for (const auto& shard : status->shards) {
    EXPECT_TRUE(shard.written_here);
    EXPECT_EQ(shard.generation, 0u);
    EXPECT_EQ(shard.cursor, "");
    EXPECT_EQ(shard.segments, 0u);
    pending += shard.pending;
  }
  EXPECT_GE(pending, 29u);
  EXPECT_EQ(status->documents, 0u);

  on_a.tick(1000);
  status = on_a.status("mail");
  EXPECT_EQ(status->documents, 29u);
  EXPECT_EQ(status->deleted, 0u);
  EXPECT_EQ(status->segments, 2u);
  EXPECT_GT(status->bytes, 0u);
  EXPECT_EQ(status->merges_owed, 0u);
  std::uint64_t bytes = 0;
  for (const auto& shard : status->shards) {
    EXPECT_EQ(shard.cursor, "31");
    EXPECT_EQ(shard.generation, 1u);
    EXPECT_EQ(shard.pending, 0u);
    EXPECT_GT(shard.documents, 5u);
    bytes += shard.bytes;
  }
  EXPECT_EQ(bytes, status->bytes);

  source.remove("mail", "m3", 2);
  on_a.changed("mail");
  on_a.tick(2000);
  on_a.tick(3000);
  status = on_a.status("mail");
  EXPECT_EQ(status->documents, 28u);
  EXPECT_EQ(status->deleted, 1u);

  const auto seen = on_b.status("mail");  // another node sees the same manifests, and writes none of them
  ASSERT_TRUE(seen);
  EXPECT_EQ(seen->documents, 28u);
  for (const auto& shard : seen->shards) EXPECT_FALSE(shard.written_here);
}

// Law 2: the tick that flushes a merge's last input starts the merge on the host's background and returns, the
// manifest as it was; a tick after the background has run it commits it.
TEST(IndexesStatus, SaysWhenAMergeIsOwed) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  auto bounds = within_bounds(256);
  bounds.merge.segments_per_tier = 2;
  fintan::test::HeldBackground background;
  Indexes indexes(node, node, node, background, source, bounds);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  indexes.changed("mail");
  indexes.tick(0);
  indexes.tick(1000);
  source.put("mail", "b");
  indexes.changed("mail");
  indexes.tick(2000);
  indexes.tick(3000);  // the second flush, and the merge it owes started in the same tick
  EXPECT_EQ(background.held(), 1u);
  auto status = indexes.status("mail");
  EXPECT_EQ(status->segments, 2u);
  EXPECT_EQ(status->merges_owed, 1u);
  ASSERT_EQ(status->shards.size(), 1u);
  EXPECT_TRUE(status->shards[0].merge_owed);
  indexes.tick(4000);  // not yet run: nothing to commit, and nothing started again
  EXPECT_EQ(background.held(), 1u);
  EXPECT_EQ(indexes.status("mail")->segments, 2u);
  EXPECT_EQ(background.run_all(), 1u);
  indexes.tick(5000);
  status = indexes.status("mail");
  EXPECT_EQ(status->segments, 1u);
  EXPECT_EQ(status->merges_owed, 0u);
  EXPECT_EQ(status->documents, 2u);
}

// A mapping update: the record's schema grows under the index's lease, an equal field list changes nothing, and a field
// changed or missing is refused.
TEST(Indexes, EvolvesAnIndexsSchema) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  auto fields = schema().fields();
  EXPECT_FALSE(indexes.evolve("other", fields));

  const auto commits = cluster.commits();
  const auto same = indexes.evolve("mail", fields);
  ASSERT_TRUE(same);
  EXPECT_EQ(same->version(), 1u);
  EXPECT_EQ(cluster.commits(), commits);

  fields.push_back(Field{"label", FieldType::kKeyword, true, {}, false});
  const auto later = indexes.evolve("mail", fields);
  ASSERT_TRUE(later);
  EXPECT_EQ(later->version(), 2u);
  EXPECT_EQ(indexes.schema("mail"), later);
  EXPECT_EQ(indexes.status("mail")->incarnation, 1u);

  fields.pop_back();
  EXPECT_THROW(indexes.evolve("mail", fields), std::invalid_argument);
  EXPECT_THROW(indexes.evolve("Mail", fields), std::invalid_argument);
  EXPECT_EQ(indexes.schema("mail"), later);
}

// The writer of an index whose schema grows takes the new fields at its next tick, without letting go.
TEST(IndexesWriting, AWriterTakesItsIndexsLaterSchema) {
  FakeCluster cluster;
  FakeSource source;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  ASSERT_TRUE(indexes.create("mail", schema()));
  source.put("mail", "a");
  indexes.changed("mail");
  indexes.tick(0);
  ASSERT_EQ(indexes.writers(), 1u);

  auto fields = schema().fields();
  fields.push_back(Field{"label", FieldType::kKeyword, true, {}, false});
  ASSERT_TRUE(indexes.evolve("mail", fields));
  source.put("mail", "b", 1, "label");
  indexes.changed("mail");
  const auto report = indexes.tick(500);
  EXPECT_TRUE(report.refused.empty());
  EXPECT_EQ(indexes.writers(), 1u);
  indexes.tick(1500);
  EXPECT_EQ(sole(indexes.committed("mail")), "2");
  query::Request request = everything();
  request.query.node = query::Exists{"label"};
  EXPECT_EQ(ids_of(indexes.search("mail", request)), (std::vector<std::string>{"b"}));
}
