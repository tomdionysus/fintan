//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/test/api_node.h"
#include "fintan/test/fake_owners.h"
#include "fintan/test/fake_store.h"
#include "server/api.h"

// A write sent to a node that does not own its index: done by the owner, and answered by the node asked as the owner
// answered it. Two nodes over one fake store, each asked through the other's API.

namespace fintan::test {
namespace {

namespace json = dannan::json;
using dannan::http::Status;
using dannan::http::Verb;
using server::Access;
using server::ApiReply;

struct Pair {
  FakeCluster documents, space;
  FakePeers peers;
  ApiNode a{documents, space, "a", {}, &peers};
  ApiNode b{documents, space, "b", {}, &peers};
};

using Segments = std::vector<std::string>;

struct Asked {
  std::multimap<std::string, std::string> query = {};
  Access access = Access::everything();
};

void ask(ApiNode& node, std::optional<ApiReply>& out, Verb method, Segments segments, std::string body = "", Asked with = {}) {
  server::ApiRequest request;
  request.method = method;
  request.segments = std::move(segments);
  request.query = std::move(with.query);
  request.body = std::move(body);
  request.access = std::move(with.access);
  node.api.handle(request, [&out](ApiReply reply) {
    EXPECT_FALSE(out) << "answered twice";
    out = std::move(reply);
  });
}

ApiReply call(ApiNode& node, Verb method, Segments segments, std::string body = "", Asked with = {}) {
  std::optional<ApiReply> out;
  ask(node, out, method, std::move(segments), std::move(body), std::move(with));
  EXPECT_TRUE(out) << "not answered";
  return out.value_or(ApiReply{});
}

std::string error_type(const ApiReply& reply) {
  if (!reply.body || !reply.body->is_object() || !reply.body->as_object().contains("error")) return "<no error>";
  return std::string(reply.body->at("error").at("type").as_string());
}

json::value parsed(std::string_view text) { return json::parse(text).value(); }

TEST(ServerForwarding, ADocumentsWritesGoToTheOwner) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);

  const auto created = call(pair.b, Verb::put, {"x", "_doc", "1"}, R"({"v": 1})");
  EXPECT_EQ(created.status, Status::created);
  EXPECT_EQ(created.body->at("result").as_string(), "created");
  EXPECT_EQ(pair.documents.holder("x"), "a");
  EXPECT_EQ(call(pair.a, Verb::get, {"x", "_source", "1"}).body, parsed(R"({"v": 1})"));

  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_create", "1"}, "{}").status, Status::conflict);
  EXPECT_EQ(call(pair.b, Verb::post, {"x", "_update", "1"}, R"({"doc": {"w": 2}})").status, Status::ok);
  EXPECT_EQ(call(pair.b, Verb::get, {"x", "_source", "1"}).body, parsed(R"({"v": 1, "w": 2})"));
  EXPECT_EQ(call(pair.b, Verb::delete_, {"x", "_doc", "1"}).body->at("result").as_string(), "deleted");
  EXPECT_EQ(call(pair.b, Verb::delete_, {"x", "_doc", "1"}).status, Status::not_found);

  // The owner makes the id.
  const auto posted = call(pair.b, Verb::post, {"x", "_doc"}, R"({"v": 2})");
  EXPECT_EQ(posted.status, Status::created);
  EXPECT_EQ(posted.body->at("_id").as_string(), "id-1");
  EXPECT_EQ(pair.a.ids, 1);
}

TEST(ServerForwarding, AnIndexsOwnRequestsGoToTheOwner) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  EXPECT_EQ(error_type(call(pair.b, Verb::put, {"x"})), "resource_already_exists_exception");
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_mapping"}, R"({"properties": {"t": {"type": "keyword"}}})").status, Status::ok);
  EXPECT_TRUE(pair.a.indexes.schema("x")->find("t"));
  EXPECT_EQ(call(pair.b, Verb::delete_, {"x"}).status, Status::ok);
  EXPECT_FALSE(pair.a.indexes.schema("x"));

  // A new index is the node's that is asked for it.
  EXPECT_EQ(call(pair.b, Verb::put, {"y"}).status, Status::ok);
  EXPECT_EQ(pair.documents.holder("y"), "b");
  // A name no index may have is refused without asking anyone.
  const auto asked = pair.peers.asked;
  EXPECT_EQ(error_type(call(pair.b, Verb::put, {"Upper"})), "invalid_index_name_exception");
  EXPECT_EQ(pair.peers.asked, asked);
}

TEST(ServerForwarding, ARefreshWaitsOnTheOwner) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  std::optional<ApiReply> write, refresh, every;
  ask(pair.b, write, Verb::put, {"x", "_doc", "1"}, "{}", {.query = {{"refresh", "wait_for"}}});
  ask(pair.b, refresh, Verb::post, {"x", "_refresh"});
  ask(pair.b, every, Verb::post, {"_refresh"});
  EXPECT_FALSE(write || refresh || every);
  EXPECT_EQ(pair.a.api.waiting(), 3u);
  EXPECT_EQ(pair.b.api.waiting(), 0u);
  pair.a.indexes.tick(0);
  pair.a.indexes.tick(2000);
  pair.a.api.tick(2000);
  ASSERT_TRUE(write && refresh && every);
  EXPECT_EQ(write->status, Status::created);
  EXPECT_EQ(refresh->body, parsed(R"({"_shards": {"total": 1, "successful": 1, "failed": 0}})"));
  EXPECT_EQ(every->body, parsed(R"({"_shards": {"total": 1, "successful": 1, "failed": 0}})"));
}

TEST(ServerForwarding, ABulkIsSplitByOwnerAndKeepsItsOrder) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  ASSERT_EQ(call(pair.b, Verb::put, {"y"}).status, Status::ok);
  const std::string body = R"({"index": {"_index": "x", "_id": "1"}}
{"v": 1}
{"index": {"_index": "y", "_id": "2"}}
{"v": 2}
{"delete": {"_index": "x", "_id": "none"}}
{"create": {"_id": "3"}}
{"v": 3}
{"create": {"_index": "x", "_id": "1"}}
{"v": 4}
)";
  const auto reply = call(pair.b, Verb::post, {"x", "_bulk"}, body);
  ASSERT_EQ(reply.status, Status::ok);
  EXPECT_EQ(pair.peers.asked, 1u);
  EXPECT_TRUE(reply.body->at("errors").as_bool());
  const auto& items = reply.body->at("items").as_array();
  ASSERT_EQ(items.size(), 5u);
  EXPECT_EQ(items[0].at("index").at("_index").as_string(), "x");
  EXPECT_EQ(items[0].at("index").at("status").as_int64(), 201);
  EXPECT_EQ(items[1].at("index").at("_index").as_string(), "y");
  EXPECT_EQ(items[1].at("index").at("status").as_int64(), 201);
  EXPECT_EQ(items[2].at("delete").at("status").as_int64(), 404);
  EXPECT_EQ(items[3].at("create").at("_id").as_string(), "3");
  EXPECT_EQ(items[3].at("create").at("status").as_int64(), 201);
  EXPECT_EQ(items[4].at("create").at("status").as_int64(), 409);

  // None failing, and the part elsewhere waited for.
  std::optional<ApiReply> waited;
  ask(pair.b, waited, Verb::post, {"_bulk"}, "{\"index\": {\"_index\": \"x\", \"_id\": \"5\"}}\n{}\n", {.query = {{"refresh", "true"}}});
  EXPECT_FALSE(waited);
  pair.a.indexes.tick(0);
  pair.a.indexes.tick(2000);
  pair.a.api.tick(2000);
  ASSERT_TRUE(waited);
  EXPECT_FALSE(waited->body->at("errors").as_bool());
}

TEST(ServerForwarding, AWriteGoesToAnOwnerTheNodesViewDoesNotYetHold) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  pair.peers.unseen = {"x"};
  // b finds no owner in its view, is refused the index, and sends the write to the holder the store named.
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_doc", "1"}, R"({"v": 1})").status, Status::created);
  EXPECT_EQ(pair.documents.holder("x"), "a");
  EXPECT_EQ(pair.peers.asked, 1u);
  EXPECT_EQ(call(pair.a, Verb::get, {"x", "_source", "1"}).body, parsed(R"({"v": 1})"));
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_mapping"}, R"({"properties": {"t": {"type": "keyword"}}})").status, Status::ok);
  EXPECT_TRUE(pair.a.indexes.schema("x")->find("t"));

  const auto bulk = call(pair.b, Verb::post, {"_bulk"}, R"({"index": {"_index": "x", "_id": "2"}}
{"v": 2}
{"delete": {"_index": "x", "_id": "1"}}
)");
  ASSERT_EQ(bulk.status, Status::ok);
  EXPECT_FALSE(bulk.body->at("errors").as_bool());
  EXPECT_EQ(pair.peers.asked, 3u);
  EXPECT_EQ(call(pair.a, Verb::get, {"x", "_source", "2"}).body, parsed(R"({"v": 2})"));
  EXPECT_EQ(call(pair.a, Verb::get, {"x", "_doc", "1"}).status, Status::not_found);

  // A holder that cannot be asked is none: the write here is refused as unavailable, and nobody is asked.
  pair.peers.nodes.erase("a");
  EXPECT_EQ(error_type(call(pair.b, Verb::delete_, {"x", "_doc", "2"})), "unavailable_shards_exception");
  EXPECT_EQ(pair.peers.asked, 3u);
}

TEST(ServerForwarding, AnOwnerThatDoesNotAnswerIsUnavailable) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  ASSERT_EQ(call(pair.b, Verb::put, {"y"}).status, Status::ok);
  pair.peers.silent = {"a"};
  const auto refused = call(pair.b, Verb::put, {"x", "_doc", "1"}, "{}");
  EXPECT_EQ(refused.status, Status::service_unavailable);
  EXPECT_EQ(error_type(refused), "unavailable_shards_exception");
  EXPECT_NE(refused.body->at("error").at("reason").as_string().find("may have been made"), std::string::npos);

  EXPECT_EQ(call(pair.b, Verb::post, {"_refresh"}).body, parsed(R"({"_shards": {"total": 2, "successful": 1, "failed": 1}})"));

  const auto bulk = call(pair.b, Verb::post, {"_bulk"}, R"({"index": {"_index": "x", "_id": "1"}}
{}
{"index": {"_index": "y", "_id": "2"}}
{}
)");
  EXPECT_TRUE(bulk.body->at("errors").as_bool());
  const auto& items = bulk.body->at("items").as_array();
  EXPECT_EQ(items[0].at("index").at("status").as_int64(), 503);
  EXPECT_EQ(items[0].at("index").at("_id").as_string(), "1");
  EXPECT_EQ(items[0].at("index").at("error").at("type").as_string(), "unavailable_shards_exception");
  EXPECT_EQ(items[1].at("index").at("status").as_int64(), 201);
}

TEST(ServerForwarding, ARequestIsForwardedOnce) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  // Sent to b by a node that took it for the owner: b does not send it on to a.
  server::ApiRequest request;
  request.method = Verb::put;
  request.segments = {"x", "_doc", "1"};
  request.body = "{}";
  request.access = Access::everything();
  request.forwarded = true;
  std::optional<ApiReply> out;
  pair.b.api.handle(request, [&](ApiReply reply) { out = std::move(reply); });
  ASSERT_TRUE(out);
  EXPECT_EQ(error_type(*out), "unavailable_shards_exception");
  EXPECT_EQ(pair.peers.asked, 0u);
}

TEST(ServerForwarding, TheCallersAccessIsCheckedHereAndThere) {
  Pair pair;
  ASSERT_EQ(call(pair.a, Verb::put, {"x"}).status, Status::ok);
  const Access reader("r", {server::Grant{{"*"}, {server::Privilege::read}}});
  const Access writer("w", {server::Grant{{"x"}, {server::Privilege::write}}});
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_doc", "1"}, "{}", {.access = reader}).status, Status::forbidden);
  const auto bulk = call(pair.b, Verb::post, {"x", "_bulk"}, "{\"delete\": {\"_id\": \"1\"}}\n", {.access = reader});
  EXPECT_EQ(bulk.body->at("items").at(0).at("delete").at("status").as_int64(), 403);
  EXPECT_EQ(pair.peers.asked, 0u);
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_doc", "1"}, "{}", {.access = writer}).status, Status::created);

  // Dropped, and its lease still a's: a writer may not create it, and a says so, as b cannot know.
  ASSERT_EQ(call(pair.a, Verb::delete_, {"x"}).status, Status::ok);
  ASSERT_EQ(pair.documents.holder("x"), "a");
  EXPECT_EQ(call(pair.b, Verb::put, {"x", "_doc", "1"}, "{}", {.access = writer}).status, Status::forbidden);
  EXPECT_EQ(pair.peers.asked, 2u);
}

}  // namespace
}  // namespace fintan::test
