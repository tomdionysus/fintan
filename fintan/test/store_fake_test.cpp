//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

#include "fintan/test/fake_store.h"
#include "fintan/test/store_contract.h"

// The fake store meets the ports' contract, and its faults and its lease moves behave as the tests that use it assume.

namespace fintan::test {
namespace {

const auto no_wait = [](auto&&) {};

TEST(FakeStore, MeetsTheContract) {
  FakeCluster cluster;
  FakeNode node(cluster, "node-a");
  check_objects(node);
  check_registers(node, "i/0/", no_wait);
  check_leases(node, "fintan/i/0");
}

TEST(FakeStore, NodesShareOneView) {
  FakeCluster cluster;
  FakeNode a(cluster, "node-a");
  FakeNode b(cluster, "node-b");
  const auto id = a.put("bytes");
  EXPECT_EQ(b.get(id), "bytes");
  a.commit({store::RegisterOp::put("k", "v", {id})});
  EXPECT_EQ(b.read("k"), "v");
  EXPECT_EQ(cluster.registers().at("k").refs, std::vector<std::string>{id});
}

TEST(FakeStore, ALeaseHeldElsewhereIsNotTaken) {
  FakeCluster cluster;
  FakeNode a(cluster, "node-a");
  FakeNode b(cluster, "node-b");
  const auto held = a.acquire("l").mine;
  ASSERT_TRUE(held);
  const auto refused = b.acquire("l");
  EXPECT_EQ(refused.mine, std::nullopt);
  EXPECT_EQ(refused.other, held);  // the holder is named
  EXPECT_FALSE(b.stands("l", *held) && held->holder == "node-b");

  const auto taken = cluster.take_over("l", "node-b");
  EXPECT_EQ(taken.epoch, held->epoch + 1);
  EXPECT_FALSE(a.stands("l", *held));
  EXPECT_TRUE(b.stands("l", taken));
  EXPECT_EQ(b.acquire("l").mine, taken);
}

TEST(FakeStore, RefusalsDoNothing) {
  FakeCluster cluster;
  FakeNode node(cluster, "node-a");
  cluster.refuse_next(2);
  EXPECT_THROW(node.put("x"), store::Unavailable);
  EXPECT_THROW(node.commit({store::RegisterOp::put("k", "v", {})}), store::Unavailable);
  EXPECT_EQ(cluster.object_count(), 0u);
  EXPECT_EQ(node.read("k"), std::nullopt);
  node.commit({store::RegisterOp::put("k", "v", {})});
  EXPECT_EQ(node.read("k"), "v");
}

TEST(FakeStore, ALostReplyStillLands) {
  FakeCluster cluster;
  FakeNode node(cluster, "node-a");
  cluster.lose_next_commit_reply();
  EXPECT_THROW(node.commit({store::RegisterOp::put("k", "v", {})}), store::Unavailable);
  EXPECT_EQ(node.read("k"), "v");
}

TEST(FakeStore, RefusesAnObjectPastItsBound) {
  FakeCluster cluster;
  FakeNode node(cluster, "node-a", 4);
  EXPECT_EQ(node.max_bytes(), 4u);
  EXPECT_THROW(node.put("12345"), std::invalid_argument);
}

}  // namespace
}  // namespace fintan::test
