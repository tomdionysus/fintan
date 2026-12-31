//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "dagda/test/fixtures/cluster.h"
#include "dannan/identity/node_id.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_owners.h"
#include "fintan/test/fake_shard_nodes.h"
#include "fintan/test/fake_source.h"
#include "fintan/test/fake_store.h"
#include "server/node_shards.h"
#include "server/scatter.h"
#include "server/shard_codec.h"
#include "server/worker.h"

// The scattered search's port between real nodes: the messages registered as fintand's root registers them. The indexes
// are over the fake store, which has no lock, so every node's are used on one worker.

namespace fintan::test {
namespace {

// Merges at once, on the caller's thread: the worker.
InlineBackground at_once;

using server::GatherAnswer;
using server::GatherAsk;
using server::IndexAnswer;
using server::ShardFailure;
using server::ShareAnswer;
using server::ShareAsk;
using std::chrono::milliseconds;

constexpr milliseconds kWithin{10000};
constexpr std::uint32_t kShards = 16;

query::Request everything() {
  query::Request request;
  request.query.node = query::MatchAll{};
  request.size = 100;
  return request;
}

struct ServerNodeShardsDagda : testing::Test {
  // Made before the nodes, so it goes after them: a node's io thread may still post a late answer to its executor, as fintand's
  // worker outlives the node.
  server::Worker worker;
  dagda::test::Cluster nodes;
  dagda::test::ClusterNode& a = nodes.add("a");
  dagda::test::ClusterNode& b = nodes.add("b");
  dagda::test::ClusterNode& c = nodes.add("c");

  FakeCluster cluster, leases;
  FakeSource source;
  FakeNode store_a{cluster, "a"}, store_b{cluster, "b"}, store_c{cluster, "c"};
  index::Indexes index_a{store_a, store_a, store_a, at_once, source}, index_b{store_b, store_b, store_b, at_once, source},
      index_c{store_c, store_c, store_c, at_once, source};
  std::atomic<int> questions{0};

  void SetUp() override {
    for (auto* node : {&a, &b, &c}) {
      node->open();
      server::register_shard_search(node->context().routes());
      node->start();
    }
    ASSERT_TRUE(nodes.converged());
    ASSERT_TRUE(index_a.create("mail", differential::schema(), kShards));
    for (int i = 0; i < 40; ++i) source.put("mail", "d" + std::to_string(i));
    index_a.changed("mail");
    index_a.tick(1000);
    index_a.tick(2000);
    worker.start();
  }
  void TearDown() override { worker.stop(); }

  static std::string id(dagda::test::ClusterNode& node) { return dannan::identity::to_string(node.id()); }

  std::function<void(std::function<void()>)> post() {
    return [this](std::function<void()> job) {
      ++questions;
      worker.post(std::move(job));
    };
  }

  // What `ask`, run on the worker, is answered.
  template <typename T>
  T answered(std::function<void(std::function<void(T)>)> ask) {
    const auto got = std::make_shared<std::promise<T>>();
    auto answer = got->get_future();
    worker.post([got, ask = std::move(ask)] { ask([got](T given) { got->set_value(std::move(given)); }); });
    if (answer.wait_for(std::chrono::seconds(30)) == std::future_status::ready) return answer.get();
    ADD_FAILURE() << "not answered";
    return T{};
  }
  GatherAnswer gather(server::NodeShards& shards, const std::string& node, const GatherAsk& ask, milliseconds within = kWithin) {
    return answered<GatherAnswer>([&shards, node, ask, within](auto done) { shards.gather(node, ask, within, std::move(done)); });
  }
  ShareAnswer share(server::NodeShards& shards, const std::string& node, const ShareAsk& ask, milliseconds within = kWithin) {
    return answered<ShareAnswer>([&shards, node, ask, within](auto done) { shards.share(node, ask, within, std::move(done)); });
  }
};

GatherAsk all_of_mail() {
  GatherAsk ask{.index = "mail", .incarnation = 1, .shards = std::vector<std::uint32_t>(kShards), .query = everything().query};
  std::iota(ask.shards.begin(), ask.shards.end(), 0u);
  return ask;
}

TEST_F(ServerNodeShardsDagda, AsksBothRoundsOfAnotherNode) {
  server::NodeShards shards(a.context(), worker.executor());
  const auto ask = all_of_mail();

  // No handler yet: an answer all the same, a failure.
  const auto unheard = gather(shards, id(b), ask);
  EXPECT_EQ(unheard.failure, ShardFailure::kFailed);
  EXPECT_NE(unheard.why, "");

  server::ShardQuestions answering(b.context(), post(), index_b);
  const auto gathered = gather(shards, id(b), ask);
  ASSERT_TRUE(gathered.value) << gathered.why;
  EXPECT_EQ(gathered.value->read.size(), kShards);
  EXPECT_TRUE(gathered.value->missing.empty());

  ShareAsk second{.index = "mail", .incarnation = 1, .shards = gathered.value->read, .statistics = gathered.value->statistics, .request = everything()};
  const auto shared = share(shards, id(b), second);
  ASSERT_TRUE(shared.value) << shared.why;
  EXPECT_EQ(shared.value->share.total, 40u);
  // To the byte as the node answers by itself.
  const auto itself = answered<ShareAnswer>([&](auto done) { done(server::answer(index_b, second)); });
  EXPECT_EQ(server::encode(shared), server::encode(itself));

  // A failure the node names crosses as itself.
  auto other = ask;
  other.index = "post";
  EXPECT_EQ(gather(shards, id(b), other).failure, ShardFailure::kAbsent);
  second.index = "post";
  EXPECT_EQ(share(shards, id(b), second).failure, ShardFailure::kAbsent);

  answering.stop();
  EXPECT_EQ(gather(shards, id(b), ask).failure, ShardFailure::kFailed);
}

TEST_F(ServerNodeShardsDagda, GivesUpOnANodeThatIsSilentOrGone) {
  server::NodeShards shards(a.context(), worker.executor());
  std::vector<std::function<void()>> held;
  {
    server::ShardQuestions answering(b.context(), [&](std::function<void()> job) { held.push_back(std::move(job)); }, index_b);
    const auto before = std::chrono::steady_clock::now();
    const auto late = gather(shards, id(b), all_of_mail(), milliseconds(500));
    EXPECT_EQ(late.failure, ShardFailure::kFailed);
    EXPECT_NE(late.why, "");
    const auto took = std::chrono::steady_clock::now() - before;
    EXPECT_GE(took, milliseconds(400));
    EXPECT_LT(took, milliseconds(5000));
  }
  EXPECT_EQ(held.size(), 1u);
  held.clear();  // the answer it holds, before its node

  // A job the worker lets go of refuses the question at once.
  server::ShardQuestions dropping(b.context(), [](const std::function<void()>&) {}, index_b);
  const auto before = std::chrono::steady_clock::now();
  EXPECT_EQ(share(shards, id(b), ShareAsk{}).failure, ShardFailure::kFailed);
  EXPECT_LT(std::chrono::steady_clock::now() - before, milliseconds(5000));

  const auto gone = gather(shards, std::string(32, '0'), all_of_mail());
  EXPECT_EQ(gone.failure, ShardFailure::kFailed);
  EXPECT_EQ(gone.why, "the node is gone");
}

TEST_F(ServerNodeShardsDagda, CarriesAWholeScatteredSearch) {
  server::NodeShards shards(a.context(), worker.executor());
  server::ShardQuestions from_b(b.context(), post(), index_b);
  server::ShardQuestions from_c(c.context(), post(), index_c);
  FakePeers peers;
  for (auto* node : {&a, &b, &c}) peers.nodes[id(*node)] = {};
  FakeOwners owners(leases, id(a), &peers);
  const SetTime time;
  server::Scatter scatter(index_a, shards, owners, time, {.documents = 1, .deadline = 2 * kWithin});
  const auto got = answered<IndexAnswer>([&](auto done) { scatter.search("mail", everything(), std::move(done)); });
  ASSERT_TRUE(got.results);
  EXPECT_TRUE(got.failed.empty());
  EXPECT_EQ(got.shards, kShards);
  EXPECT_EQ(got.results->total, 40u);
  EXPECT_EQ(got.results->hits.size(), 40u);
  EXPECT_GE(questions, 2);  // both rounds, of one other node at the least
}

}  // namespace
}  // namespace fintan::test
