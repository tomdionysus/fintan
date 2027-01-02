//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/reference/reference_index.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_owners.h"
#include "fintan/test/fake_shard_nodes.h"
#include "fintan/test/fake_source.h"
#include "fintan/test/fake_store.h"
#include "server/scatter.h"

// The scattered search's rounds over three nodes of one fake store: its answers against the reference index's, which
// index is scattered, and what becomes of a node or a shard that fails between them.

using fintan::index::Change;
using fintan::index::Indexes;
using fintan::server::IndexAnswer;
using fintan::server::node_for;
using fintan::server::Scatter;
using fintan::server::ScatterOptions;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
using fintan::test::FakeOwners;
using fintan::test::FakePeers;
using fintan::test::FakeShardNodes;
using fintan::test::FakeSource;
using fintan::test::SetTime;
using std::chrono::milliseconds;
namespace query = fintan::query;

namespace {

// The background that runs a merge at once, within the call that starts it.
fintan::test::InlineBackground at_once;

using fintan::test::differential::schema;

constexpr milliseconds kDeadline{8000};
constexpr std::uint32_t kShards = 16;

query::Request everything() {
  query::Request request;
  request.query.node = query::MatchAll{};
  request.size = 100;
  return request;
}

// Three nodes, the search asked of "a".
struct Three : testing::Test {
  FakeCluster cluster, leases;
  FakeSource source;
  FakeNode node_a{cluster, "a"}, node_b{cluster, "b"}, node_c{cluster, "c"};
  Indexes a{node_a, node_a, node_a, at_once, source}, b{node_b, node_b, node_b, at_once, source}, c{node_c, node_c, node_c, at_once, source};
  FakePeers peers;
  FakeOwners owners{leases, "a", &peers};
  SetTime time;
  FakeShardNodes others{time};
  Scatter scatter{a, others, owners, time, ScatterOptions{.documents = 1, .deadline = kDeadline}};
  std::int64_t now = 0;

  void SetUp() override {
    for (const auto* id : {"a", "b", "c"}) peers.nodes[id] = {};
    others.nodes = {{"b", &b}, {"c", &c}};
  }

  void commit(const std::string& index) {
    a.changed(index);
    a.tick(now += 1000);
    a.tick(now += 1000);
  }

  // An index of forty documents over sixteen shards, so that each node has some.
  void mail() {
    ASSERT_TRUE(a.create("mail", schema(), kShards));
    ASSERT_EQ(shards_by_node().size(), 3u);
    for (int i = 0; i < 40; ++i) source.put("mail", "d" + std::to_string(i));
    commit("mail");
  }

  IndexAnswer ask(const std::string& index, const query::Request& request) {
    std::optional<IndexAnswer> out;
    scatter.search(index, request, [&](IndexAnswer answer) {
      EXPECT_FALSE(out) << "answered twice";
      out = std::move(answer);
    });
    EXPECT_TRUE(out) << "not answered";
    return out ? std::move(*out) : IndexAnswer{};
  }

  std::map<std::string, std::vector<std::uint32_t>> shards_by_node() {
    std::map<std::string, std::vector<std::uint32_t>> out;
    for (std::uint32_t shard = 0; shard < kShards; ++shard) out[node_for({"a", "b", "c"}, "mail", 1, shard)].push_back(shard);
    return out;
  }

  static std::vector<std::uint32_t> shards(const IndexAnswer& answer) {
    std::vector<std::uint32_t> out;
    for (const auto& failed : answer.failed) out.push_back(failed.shard);
    return out;
  }
};

using ServerScatter = Three;

}  // namespace

TEST(ServerScatterNodes, ANodeLeavingMovesOnlyItsOwnShards) {
  const std::vector<std::string> all{"a", "b", "c"}, fewer{"a", "c"};
  std::map<std::string, int> held;
  for (std::uint32_t shard = 0; shard < 3000; ++shard) {
    const auto node = node_for(all, "mail", 1, shard);
    ++held[node];
    const auto after = node_for(fewer, "mail", 1, shard);
    if (node != "b") {
      EXPECT_EQ(after, node) << shard;
    }
    EXPECT_NE(after, "b");
  }
  for (const auto& node : all) EXPECT_NEAR(held[node], 1000, 150) << node;
  EXPECT_EQ(node_for({"c", "b", "a"}, "mail", 1, 5), node_for(all, "mail", 1, 5));
  EXPECT_EQ(node_for({}, "mail", 1, 5), "");
}

TEST_F(ServerScatter, AnswersAsTheReferenceIndex) {
  using fintan::test::differential::differ;
  using fintan::test::differential::Generator;
  using fintan::test::differential::Tally;
  Tally tally;
  for (std::uint64_t seed = 1101; seed < 1107; ++seed) {
    Generator generate(seed);
    const auto name = "mail" + std::to_string(seed);
    ASSERT_TRUE(a.create(name, schema(), 2 + seed % 5));
    fintan::reference::ReferenceIndex reference(schema());
    for (const auto& document : generate.corpus(60)) {
      reference.put(document);
      source.changes[name].push_back(Change{document.id, document.version, document});
    }
    commit(name);
    const auto search = [&](const query::Request& request) {
      auto answer = ask(name, request);
      if (answer.error) std::rethrow_exception(answer.error);
      EXPECT_TRUE(answer.failed.empty());
      EXPECT_EQ(answer.shards, 2 + seed % 5);
      return answer.results.value_or(query::Results{});
    };
    for (int r = 0; r < 40; ++r)
      differ(tally, reference, search, generate.request(true), true, "seed " + std::to_string(seed) + " request " + std::to_string(r));
  }
  EXPECT_GT(tally.hits, 6 * 40 / 5) << tally.refused << " refused";
  EXPECT_GT(others.gathers, 200u);
  EXPECT_GT(others.shares, 200u);
}

TEST_F(ServerScatter, SearchesHereWhatIsNotLargeOrHasNoOtherNode) {
  mail();
  Scatter larger{a, others, owners, time, ScatterOptions{.documents = 41, .deadline = kDeadline}};
  std::optional<IndexAnswer> out;
  larger.search("mail", everything(), [&](IndexAnswer answer) { out = std::move(answer); });
  ASSERT_TRUE(out && out->results);
  EXPECT_EQ(out->results->total, 40u);
  EXPECT_EQ(out->shards, kShards);

  ASSERT_TRUE(a.create("small", schema()));
  source.put("small", "x");
  commit("small");
  EXPECT_EQ(ask("small", everything()).results.value().total, 1u);
  peers.nodes = {{"a", {}}};
  EXPECT_EQ(ask("mail", everything()).results.value().total, 40u);

  const auto none = ask("nowhere", everything());
  EXPECT_FALSE(none.results);
  EXPECT_FALSE(none.error);
  EXPECT_EQ(others.gathers, 0u);
}

TEST_F(ServerScatter, GoesRoundANodeThatFails) {
  mail();
  others.silent = {"b"};
  auto answer = ask("mail", everything());
  ASSERT_TRUE(answer.results);
  EXPECT_EQ(answer.results->total, 40u);
  EXPECT_TRUE(answer.failed.empty());
  EXPECT_EQ(others.gathers, 3u);  // of b and c, then of c alone
  EXPECT_LT(time.at.time_since_epoch(), kDeadline);

  // Silent from the second round on.
  others.silent.clear();
  others.before_share = [&](const std::string&) { others.silent = {"b"}; };
  answer = ask("mail", everything());
  ASSERT_TRUE(answer.results);
  EXPECT_EQ(answer.results->total, 40u);
  EXPECT_TRUE(answer.failed.empty());

  // A node whose view has no such index.
  others.before_share = nullptr;
  others.silent.clear();
  FakeCluster empty;
  FakeNode behind(empty, "b");
  Indexes sees_nothing(behind, behind, behind, at_once, source);
  others.nodes["b"] = &sees_nothing;
  answer = ask("mail", everything());
  ASSERT_TRUE(answer.results);
  EXPECT_EQ(answer.results->total, 40u);
  EXPECT_TRUE(answer.failed.empty());
}

TEST_F(ServerScatter, NamesTheShardsThatFailedAtTheLast) {
  mail();
  const auto held = shards_by_node();
  others.silent = {"b"};
  others.late = kDeadline;  // no time is left to go round it
  const auto answer = ask("mail", everything());
  ASSERT_TRUE(answer.results);
  EXPECT_EQ(answer.shards, kShards);
  EXPECT_EQ(shards(answer), held.at("b"));
  for (const auto& failed : answer.failed) {
    EXPECT_EQ(failed.node, "b");
    EXPECT_EQ(failed.why, "no reply in time");
  }
  // The hits are the other shards'.
  const auto rest = a.gather("mail", 1, held.at("b"), everything().query);
  ASSERT_TRUE(rest);
  const auto lost = a.share("mail", 1, rest->read, rest->statistics, everything());
  ASSERT_TRUE(lost);
  EXPECT_GT(lost->share.total, 0u);
  EXPECT_EQ(answer.results->total, 40u - lost->share.total);
  EXPECT_EQ(answer.results->hits.size(), answer.results->total);
}

TEST_F(ServerScatter, IsAnErrorWhenNoShardAnswers) {
  mail();
  others.silent = {"b", "c"};
  others.late = kDeadline;
  others.before_gather = [&](const std::string&) { cluster.refuse_next(1000); };
  const auto answer = ask("mail", everything());
  EXPECT_FALSE(answer.results);
  ASSERT_TRUE(answer.error);
  EXPECT_THROW(std::rethrow_exception(answer.error), fintan::store::Unavailable);

  // The index's own record unread.
  const auto unread = ask("mail", everything());
  ASSERT_TRUE(unread.error);
  EXPECT_THROW(std::rethrow_exception(unread.error), fintan::store::Unavailable);
}

TEST_F(ServerScatter, BeginsAgainWhenAShardIsWrittenBetweenTheRounds) {
  mail();
  bool written = false;
  others.before_share = [&](const std::string&) {
    if (std::exchange(written, true)) return;
    for (int i = 40; i < 80; ++i) source.put("mail", "d" + std::to_string(i));
    commit("mail");
    for (auto* node : {&b, &c}) node->search("mail", everything());  // each takes the later manifests
  };
  const auto answer = ask("mail", everything());
  ASSERT_TRUE(answer.results);
  EXPECT_EQ(answer.results->total, 80u);
  EXPECT_TRUE(answer.failed.empty());
  EXPECT_GT(others.gathers, 2u);
}

TEST_F(ServerScatter, NeverEndsOnAShardAlwaysBeingWritten) {
  mail();
  int next = 40;
  others.before_share = [&](const std::string&) {
    for (int i = 0; i < 40; ++i) source.put("mail", "d" + std::to_string(next++));
    commit("mail");
    for (auto* node : {&b, &c}) node->search("mail", everything());
  };
  const auto answer = ask("mail", everything());
  EXPECT_EQ(others.gathers, 6u);  // three times, of two nodes
  ASSERT_TRUE(answer.results);
  ASSERT_FALSE(answer.failed.empty());
  EXPECT_EQ(answer.failed.front().why, "the shard changed while it was searched");
}

TEST_F(ServerScatter, RefusesWhatOneNodesSearchRefuses) {
  mail();
  auto request = everything();
  request.size = query::kMaxResultWindow + 1;
  const auto answer = ask("mail", request);
  EXPECT_FALSE(answer.results);
  ASSERT_TRUE(answer.error);
  EXPECT_THROW(std::rethrow_exception(answer.error), std::invalid_argument);
  EXPECT_LE(others.gathers, 2u);  // not begun again
}

// A share too large to send has the index searched here, so its answer is still exact.
TEST_F(ServerScatter, SearchesHereWhatIsTooLargeToSend) {
  mail();
  fintan::schema::Document many{"many", 1, {}};
  for (std::size_t i = 0; i <= query::kMaxBuckets; ++i) many.values.emplace_back("tag", "t" + std::to_string(i));
  source.changes["mail"].push_back(Change{many.id, many.version, many});
  commit("mail");
  auto request = everything();
  request.aggregations.push_back({"tags", query::TermsAggregation{"tag", 5}});
  const auto whole = a.search("mail", request);
  ASSERT_TRUE(whole);
  const auto answer = ask("mail", request);
  ASSERT_TRUE(answer.results);
  EXPECT_GT(others.shares, 0u);
  EXPECT_EQ(answer.results->total, 41u);
  const auto& want = std::get<std::vector<query::Bucket>>(whole->aggregations.at(0).value);
  const auto& got = std::get<std::vector<query::Bucket>>(answer.results->aggregations.at(0).value);
  ASSERT_EQ(got.size(), 5u);
  for (std::size_t i = 0; i < got.size(); ++i) EXPECT_EQ(got[i].key, want.at(i).key);

  const auto status = a.status("mail");
  std::vector<std::uint32_t> every;
  for (const auto& shard : status->shards) every.push_back(shard.range.shard);
  const auto read = b.gather("mail", 1, every, request.query);
  const auto crowded = fintan::server::answer(b, fintan::server::ShareAsk{"mail", 1, read->read, read->statistics, request});
  EXPECT_EQ(crowded.failure, fintan::server::ShardFailure::kCrowded);
  EXPECT_FALSE(crowded.value);
}
