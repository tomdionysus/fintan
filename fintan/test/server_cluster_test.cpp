//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "fintan/test/api_node.h"
#include "fintan/test/fake_store.h"
#include "server/access.h"
#include "server/api.h"

// The API under the cluster's states, from Dannan's cluster design, draft 4f, and docs/cluster.md ("Founding and
// waiting"): a node never founded that holds no store serves nothing (R27), and says so as Elasticsearch says a node
// with no cluster state does, 503 cluster_block_exception.

using dannan::http::Status;
using dannan::http::Verb;
using fintan::server::ApiReply;
using fintan::server::ApiRequest;
using fintan::test::FakeCluster;
namespace server = fintan::server;

namespace {

ApiRequest request(Verb method, std::vector<std::string> segments, std::string body = "") {
  ApiRequest out;
  out.method = method;
  out.segments = std::move(segments);
  out.body = std::move(body);
  out.access = server::Access::everything();
  return out;
}

// The answer given within handle(); none when it waits.
std::optional<ApiReply> call(fintan::test::ApiNode& node, ApiRequest asked) {
  const auto slot = std::make_shared<std::optional<ApiReply>>();
  node.api.handle(asked, [slot](ApiReply reply) { *slot = std::move(reply); });
  return std::exchange(*slot, std::nullopt);
}

std::string error_field(const ApiReply& reply, std::string_view field) {
  if (!reply.body || !reply.body->is_object()) return "<no body>";
  const auto* error = reply.body->as_object().if_contains("error");
  if (error == nullptr || !error->is_object()) return "<no error>";
  const auto* value = error->as_object().if_contains(field);
  return value != nullptr && value->is_string() ? std::string(value->as_string()) : "<none>";
}

}  // namespace

TEST(ServerCluster, ANodeNeverFoundedServesNothing) {
  FakeCluster documents, indexes;
  fintan::test::ApiNode node(documents, indexes, "a");
  node.standing.now = server::Standing{.founded = false, .holds_stores = false};

  for (auto asked : {request(Verb::get, {}), request(Verb::put, {"books", "_doc", "1"}, R"({"title":"one"})"), request(Verb::get, {"books", "_doc", "1"}),
                     request(Verb::put, {"books"}), request(Verb::post, {"_search"}, "{}")}) {
    const auto reply = call(node, asked);
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->status, Status::service_unavailable);
    EXPECT_EQ(error_field(*reply, "type"), "cluster_block_exception");
    EXPECT_NE(error_field(*reply, "reason").find("not_founded"), std::string::npos) << error_field(*reply, "reason");
  }
  // Nothing was written: once founded, the document is not there.
  node.standing.now = server::Standing{.founded = true};
  const auto after = call(node, request(Verb::get, {"books", "_doc", "1"}));
  ASSERT_TRUE(after);
  EXPECT_EQ(after->status, Status::not_found);
}

TEST(ServerCluster, ANodeWaitingWithItsStoresServesWhatItHolds) {
  FakeCluster documents, indexes;
  fintan::test::ApiNode node(documents, indexes, "a");
  node.standing.now = server::Standing{.founded = false, .holds_stores = true};

  const auto wrote = call(node, request(Verb::put, {"books", "_doc", "1"}, R"({"title":"one"})"));
  ASSERT_TRUE(wrote);
  EXPECT_EQ(wrote->status, Status::created);
  const auto read = call(node, request(Verb::get, {"books", "_doc", "1"}));
  ASSERT_TRUE(read);
  EXPECT_EQ(read->status, Status::ok);
}

TEST(ServerCluster, AFoundedNodeServes) {
  FakeCluster documents, indexes;
  fintan::test::ApiNode node(documents, indexes, "a");

  const auto reply = call(node, request(Verb::get, {}));
  ASSERT_TRUE(reply);
  EXPECT_EQ(reply->status, Status::ok);
}
