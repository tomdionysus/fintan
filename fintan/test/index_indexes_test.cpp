//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/index/indexes.h"
#include "fintan/index/manifest.h"
#include "fintan/index/shard.h"
#include "fintan/segment/encoding.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_store.h"

// The indexes in one register space over the fake store: created, listed, dropped with every register under them, their
// names checked as Elasticsearch checks them, and searched through readers held within a bound.

using fintan::index::Indexes;
using fintan::index::IndexesBounds;
using fintan::index::ShardName;
using fintan::index::ShardWriter;
using fintan::schema::Document;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace query = fintan::query;

namespace {

using fintan::test::differential::schema;

// Writes documents to the index's shard 0 under a lease of its own, flushed with the cursor.
void write(FakeNode& node, const std::string& index, const std::vector<std::string>& ids, const std::string& cursor) {
  const std::string lease_name = "fintan/" + index + "/0";
  const auto lease = node.acquire(lease_name);
  ASSERT_TRUE(lease);
  ShardWriter writer(node, node, node, lease_name, *lease, schema(), ShardName{index, 0}, {});
  for (const auto& id : ids) writer.put(Document{id, 1, {{"body", std::string("red fox")}}}, 0);
  writer.flush(cursor);
  node.release(lease_name, *lease);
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

std::size_t registers_under(const FakeCluster& cluster, const std::string& prefix) {
  std::size_t n = 0;
  for (const auto& [key, held] : cluster.registers()) n += key.starts_with(prefix);
  return n;
}

}  // namespace

TEST(Indexes, CreatesListsAndDropsIndexes) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node);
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

TEST(Indexes, SearchesAnIndexsStandingManifest) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node);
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
  FakeNode a(cluster, "n1");
  FakeNode b(cluster, "n2");
  Indexes on_a(a, a);
  Indexes on_b(b, b);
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

TEST(Indexes, HoldsReadersWithinItsBound) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, IndexesBounds{2});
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
  EXPECT_THROW(Indexes(node, node, IndexesBounds{0}), std::invalid_argument);
}

TEST(Indexes, ChecksNamesAsElasticsearchDoes) {
  FakeCluster cluster;
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node);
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
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node);
  node.commit({fintan::store::RegisterOp::put("/index/bad", "not a schema", {})});
  EXPECT_EQ(indexes.list(), (std::vector<std::string>{"bad"}));
  EXPECT_THROW(indexes.schema("bad"), fintan::segment::FormatError);
  EXPECT_THROW(indexes.search("bad", everything()), fintan::segment::FormatError);
  EXPECT_EQ(indexes.open_readers(), 0u);
  EXPECT_TRUE(indexes.drop("bad"));
}
