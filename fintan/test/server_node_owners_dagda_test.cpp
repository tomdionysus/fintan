//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "dagda/test/fixtures/cluster.h"
#include "dannan/identity/node_id.h"
#include "fintan/store/dagda_store.h"
#include "server/node_owners.h"
#include "server/worker.h"

// The owners' port between real nodes: an in-process Dagda cluster, the message registered as fintand's root registers it.

namespace fintan::test {
namespace {

using server::ApiReply;
using server::ApiRequest;
using server::OwnerAnswer;

constexpr auto kDeadline = std::chrono::milliseconds(10000);

struct Nodes {
  dagda::test::Cluster cluster;
  dagda::test::ClusterNode& a = cluster.add("a");
  dagda::test::ClusterNode& b = cluster.add("b");
  dagda::test::ClusterNode& c = cluster.add("c");

  Nodes() {
    for (auto* node : {&a, &b, &c}) {
      node->open();
      server::register_forwarding(node->context().routes());
      node->start();
    }
  }
};

// What `node` answers, asked on the worker.
OwnerAnswer ask(server::Worker& worker, server::NodeOwners& owners, const std::string& node, const ApiRequest& request) {
  const auto got = std::make_shared<std::promise<OwnerAnswer>>();
  auto answer = got->get_future();
  worker.post([&owners, got, node, request] { owners.ask(node, request, [got](OwnerAnswer given) { got->set_value(std::move(given)); }); });
  if (answer.wait_for(std::chrono::seconds(30)) != std::future_status::ready) return OwnerAnswer{std::nullopt, "the test gave up"};
  return answer.get();
}

TEST(ServerNodeOwnersDagda, AsksTheNodeThatHoldsTheLease) {
  // The workers before the nodes, so they go after them: a node's io thread may still post a late answer to a worker's
  // executor, as fintand's worker outlives the node.
  server::Worker here, there;
  Nodes nodes;
  ASSERT_TRUE(nodes.cluster.converged());
  here.start();
  there.start();
  server::NodeOwners owners(nodes.b.context(), nodes.b.api(), "fintand", kDeadline, here.executor());
  server::NodeOwners its_own(nodes.a.context(), nodes.a.api(), "fintand", kDeadline, there.executor());
  const auto a = dannan::identity::to_string(nodes.a.id());

  // Every active node, this one first.
  const auto known = owners.nodes();
  ASSERT_EQ(known.size(), 3u);
  EXPECT_TRUE(known[0].here);
  EXPECT_EQ(known[0].id, dannan::identity::to_string(nodes.b.id()));
  std::set<std::string> ids;
  for (const auto& node : known) ids.insert(node.id);
  EXPECT_EQ(ids, (std::set<std::string>{a, known[0].id, dannan::identity::to_string(nodes.c.id())}));
  EXPECT_FALSE(known[1].here || known[2].here);
  // Each holds DATA, as its record's advert says: health counts them against the copies kept.
  for (const auto& node : known) EXPECT_TRUE(node.hosts) << node.id;

  EXPECT_EQ(owners.elsewhere("x"), std::nullopt);
  store::DagdaLeases leases(nodes.a.api(), "fintand", kDeadline);
  const auto lease = leases.acquire("x").mine;
  ASSERT_TRUE(lease);
  dagda::test::wait_until([&] { return owners.elsewhere("x").has_value(); });
  EXPECT_EQ(owners.elsewhere("x"), a);
  EXPECT_EQ(its_own.elsewhere("x"), std::nullopt);

  ApiRequest request;
  request.method = dannan::http::Verb::post;
  request.segments = {"x", "_bulk"};
  request.body = std::string(3u << 20, 'b');  // past a frame
  request.access = server::Access::everything("tom");

  // No handler yet: an answer all the same, a refusal.
  const auto unheard = ask(here, owners, a, request);
  EXPECT_FALSE(unheard.reply);
  EXPECT_NE(unheard.why, "");
  EXPECT_NE(unheard.why, "the test gave up");

  ApiRequest seen;
  server::ForwardedRequests forwarded(
      nodes.a.context(), [&](std::function<void()> job) { there.post(std::move(job)); },
      [&](const ApiRequest& got, std::function<void(ApiReply)> respond) {
        seen = got;
        // Answered by a later job, as a refresh is.
        there.post([respond] { respond(ApiReply{.status = dannan::http::Status::created, .body = dannan::json::object{{"n", 1}}}); });
      });
  const auto answered = ask(here, owners, a, request);
  ASSERT_TRUE(answered.reply) << answered.why;
  EXPECT_EQ(answered.reply->status, dannan::http::Status::created);
  EXPECT_EQ(answered.reply->body, dannan::json::value(dannan::json::object{{"n", 1}}));
  EXPECT_EQ(seen.segments, request.segments);
  EXPECT_EQ(seen.body, request.body);
  EXPECT_TRUE(seen.forwarded);
  EXPECT_EQ(seen.access.subject(), "tom");

  // Released, the index is nobody's.
  leases.release("x", *lease);
  dagda::test::wait_until([&] { return !owners.elsewhere("x").has_value(); });
  EXPECT_EQ(owners.elsewhere("x"), std::nullopt);

  forwarded.stop();
  here.stop();
  there.stop();
}

TEST(ServerNodeOwnersDagda, AnOwnerThatHoldsItsAnswerIsGivenUpOn) {
  server::Worker here, there;  // before the nodes, as above
  Nodes nodes;
  ASSERT_TRUE(nodes.cluster.converged());
  here.start();
  there.start();
  server::NodeOwners owners(nodes.b.context(), nodes.b.api(), "fintand", std::chrono::milliseconds(500), here.executor());
  std::function<void(ApiReply)> held;
  server::ForwardedRequests forwarded(
      nodes.a.context(), [&](std::function<void()> job) { there.post(std::move(job)); },
      [&](const ApiRequest&, std::function<void(ApiReply)> respond) { held = std::move(respond); });
  const auto late = ask(here, owners, dannan::identity::to_string(nodes.a.id()), ApiRequest{});
  EXPECT_FALSE(late.reply);
  EXPECT_NE(late.why, "");
  EXPECT_NE(late.why, "the test gave up");
  const auto gone = ask(here, owners, std::string(32, '0'), ApiRequest{});
  EXPECT_FALSE(gone.reply);
  EXPECT_EQ(gone.why, "the node is gone");
  forwarded.stop();
  here.stop();
  there.stop();
  held = nullptr;  // the answer it held, before its node
}

}  // namespace
}  // namespace fintan::test
