//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/beast/http/verb.hpp>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/test/api_node.h"
#include "fintan/test/fake_owners.h"
#include "fintan/test/fake_store.h"
#include "server/access.h"
#include "server/api.h"
#include "server/scatter.h"

// _search, _count and _msearch over indexes large enough to be scattered, through the API of one of two nodes: the same
// answers as a node searching alone, the shards that failed named, and answers that come later.

using dannan::http::Status;
using dannan::http::Verb;
using fintan::server::ApiReply;
using fintan::server::ApiRequest;
using fintan::server::ScatterOptions;
using fintan::test::ApiNode;
using fintan::test::FakeCluster;
using fintan::test::FakePeers;
namespace json = dannan::json;
namespace server = fintan::server;

namespace {

using Query = std::vector<std::pair<std::string, std::string>>;

constexpr std::chrono::milliseconds kDeadline{8000};
constexpr std::size_t kShards = 16;

// Two nodes: "a" scatters every index, "b" none.
struct Scattered : testing::Test {
  FakeCluster documents, space;
  FakePeers peers;
  ApiNode a{documents, space, "a", {.cluster_uuid = "", .shards = kShards}, &peers, ScatterOptions{.documents = 1, .deadline = kDeadline}};
  ApiNode b{documents, space, "b", {.cluster_uuid = "", .shards = kShards}, &peers};
  std::int64_t now = 0;

  void SetUp() override { a.shard_nodes.nodes = {{"b", &b.indexes}}; }

  static void ask(ApiNode& node, std::optional<ApiReply>& out, std::vector<std::string> segments, std::string body, const Query& query = {},
                  Verb method = Verb::post) {
    ApiRequest request;
    request.method = method;
    request.segments = std::move(segments);
    for (const auto& [name, value] : query) request.query.emplace(name, value);
    request.body = std::move(body);
    request.access = server::Access::everything("tester");
    node.api.handle(request, [&out](ApiReply reply) {
      EXPECT_FALSE(out) << "answered twice";
      out = std::move(reply);
    });
  }

  static ApiReply call(ApiNode& node, std::vector<std::string> segments, std::string body, const Query& query = {}, Verb method = Verb::post) {
    std::optional<ApiReply> out;
    ask(node, out, std::move(segments), std::move(body), query, method);
    EXPECT_TRUE(out) << "not answered";
    return out.value_or(ApiReply{});
  }

  // Forty documents, "n" from 0 to 39.
  void fill(const std::string& index) {
    ASSERT_EQ(call(a, {index}, R"({"mappings": {"properties": {"n": {"type": "long"}, "t": {"type": "text"}}}})", {}, Verb::put).status, Status::ok);
    for (int i = 0; i < 40; ++i) {
      const auto source = R"({"n": )" + std::to_string(i) + R"(, "t": ")" + (i % 3 == 0 ? "red fox" : "red dog runs") + "\"}";
      ASSERT_EQ(call(a, {index, "_doc", "d" + std::to_string(i)}, source, {}, Verb::put).status, Status::created);
    }
    commit();
  }

  void commit() {
    a.indexes.tick(now);
    a.indexes.tick(now += 2000);
    a.api.tick(now);
  }

  static std::uint64_t number(const json::value& value) { return value.to_number<std::uint64_t>(); }
};

using ServerScatteredApi = Scattered;

const std::string kAll = R"({"size": 100, "sort": ["n"]})";

}  // namespace

TEST_F(ServerScatteredApi, AnswersAsANodeSearchingAlone) {
  fill("mail");
  fill("post");
  for (const auto* names : {"mail", "mail,post"}) {
    for (const auto* body : {R"({"query": {"match": {"t": "fox runs"}}, "size": 25})", R"({"sort": [{"n": "desc"}], "from": 5, "size": 7})",
                             R"({"size": 0, "aggs": {"h": {"histogram": {"field": "n", "interval": 10}}, "s": {"stats": {"field": "n"}}}})"}) {
      const auto scattered = call(a, {names, "_search"}, body);
      const auto alone = call(b, {names, "_search"}, body);
      ASSERT_EQ(scattered.status, Status::ok);
      EXPECT_EQ(scattered.body, alone.body) << names << " " << body;
    }
    const auto counted = call(a, {names, "_count"}, R"({"query": {"match": {"t": "fox"}}})");
    EXPECT_EQ(counted.status, Status::ok);
    EXPECT_EQ(counted.body, call(b, {names, "_count"}, R"({"query": {"match": {"t": "fox"}}})").body);
  }
  EXPECT_EQ(a.shard_nodes.gathers, 12u);
  EXPECT_EQ(a.shard_nodes.shares, 12u);
  EXPECT_EQ(b.shard_nodes.gathers, 0u);
}

TEST_F(ServerScatteredApi, NamesTheShardsThatFailed) {
  fill("mail");
  a.shard_nodes.silent = {"b"};
  a.shard_nodes.late = kDeadline;  // no time is left to go round it
  const auto check = [](const json::value& shards) {
    const auto failed = number(shards.at("failed"));
    EXPECT_EQ(number(shards.at("total")), kShards);
    EXPECT_GT(failed, 0u);
    EXPECT_EQ(number(shards.at("successful")), kShards - failed);
    const auto& failures = shards.at("failures").as_array();
    ASSERT_EQ(failures.size(), failed);
    EXPECT_EQ(failures[0].at("index").as_string(), "mail");
    EXPECT_EQ(failures[0].at("node").as_string(), "b");
    EXPECT_LT(number(failures[0].at("shard")), kShards);
    EXPECT_EQ(failures[0].at("reason").at("type").as_string(), "unavailable_shards_exception");
    EXPECT_EQ(failures[0].at("reason").at("reason").as_string(), "no reply in time");
  };

  const auto found = call(a, {"mail", "_search"}, kAll);
  ASSERT_EQ(found.status, Status::ok);
  check(found.body->at("_shards"));
  const auto hits = found.body->at("hits").at("hits").as_array().size();
  EXPECT_GT(hits, 0u);
  EXPECT_LT(hits, 40u);

  const auto counted = call(a, {"mail", "_count"}, "");
  ASSERT_EQ(counted.status, Status::ok);
  check(counted.body->at("_shards"));
  EXPECT_EQ(number(counted.body->at("count")), hits);

  const auto several = call(a, {"mail", "_msearch"}, "{}\n" + kAll + "\n");
  ASSERT_EQ(several.status, Status::ok);
  EXPECT_EQ(several.body->at("responses").at(0).at("status"), json::value(200));
  check(several.body->at("responses").at(0).at("_shards"));

  const auto whole = call(a, {"mail", "_search"}, kAll, {{"allow_partial_search_results", "false"}});
  EXPECT_EQ(whole.status, Status::service_unavailable);
  EXPECT_EQ(whole.body->at("error").at("type").as_string(), "search_phase_execution_exception");
  EXPECT_EQ(call(a, {"mail", "_search"}, kAll, {{"allow_partial_search_results", "true"}}).status, Status::ok);

  // Nothing failed, so nothing to refuse, and no "failures".
  a.shard_nodes.silent.clear();
  const auto healed = call(a, {"mail", "_search"}, kAll, {{"allow_partial_search_results", "false"}});
  ASSERT_EQ(healed.status, Status::ok);
  EXPECT_FALSE(healed.body->at("_shards").as_object().contains("failures"));
}

TEST_F(ServerScatteredApi, AsksForEveryIndexAtOnce) {
  fill("mail");
  fill("post");
  a.shard_nodes.hold = true;
  std::optional<ApiReply> found, counted;
  ask(a, found, {"mail,post", "_search"}, kAll);
  EXPECT_EQ(a.shard_nodes.gathers, 2u);
  ask(a, counted, {"mail,post", "_count"}, "");
  EXPECT_EQ(a.shard_nodes.gathers, 4u);
  EXPECT_FALSE(found);
  EXPECT_FALSE(counted);
  a.shard_nodes.release();
  ASSERT_TRUE(found && counted);
  EXPECT_EQ(found->body, call(b, {"mail,post", "_search"}, kAll).body);
  EXPECT_EQ(number(counted->body->at("count")), 80u);
}

TEST_F(ServerScatteredApi, GivesTheFirstErrorByIndexName) {
  fill("mail");
  fill("post");
  ASSERT_EQ(call(a, {"mail", "_doc", "far"}, R"({"n": 1000000000})", {}, Verb::put).status, Status::created);
  commit();
  // "post" fails at once, its record unread; "mail" is refused later, for too many buckets.
  a.shard_nodes.hold = true;
  a.shard_nodes.before_gather = [&](const std::string&) { space.refuse_next(1000); };
  std::optional<ApiReply> out;
  ask(a, out, {"mail,post", "_search"}, R"({"size": 0, "aggs": {"h": {"histogram": {"field": "n", "interval": 1}}}})");
  EXPECT_EQ(a.shard_nodes.gathers, 1u);
  EXPECT_FALSE(out);
  a.shard_nodes.before_gather = nullptr;
  space.refuse_next(0);
  a.shard_nodes.release();
  ASSERT_TRUE(out);
  EXPECT_EQ(out->status, Status::bad_request);
  EXPECT_EQ(out->body->at("error").at("type").as_string(), "illegal_argument_exception");
}

TEST_F(ServerScatteredApi, AnswersAnMsearchsSearchesInTurn) {
  fill("mail");
  fill("post");
  a.shard_nodes.hold = true;
  std::optional<ApiReply> out;
  ask(a, out, {"_msearch"},
      R"({"index": "mail"})"
      "\n{}\n"
      R"({"index": "none"})"
      "\n{}\n"
      R"({"index": "post"})"
      "\n{}\n");
  EXPECT_EQ(a.shard_nodes.gathers, 1u);  // of "mail" alone
  EXPECT_FALSE(out);
  a.shard_nodes.release();
  ASSERT_TRUE(out);
  EXPECT_EQ(a.shard_nodes.gathers, 2u);
  const auto& responses = out->body->at("responses").as_array();
  ASSERT_EQ(responses.size(), 3u);
  EXPECT_EQ(responses[0].at("hits").at("hits").at(0).at("_index").as_string(), "mail");
  EXPECT_EQ(responses[0].at("status"), json::value(200));
  EXPECT_EQ(responses[1].at("status"), json::value(404));
  EXPECT_EQ(responses[2].at("hits").at("hits").at(0).at("_index").as_string(), "post");
}

// took is the steady time from a search's start to its answer, in whole milliseconds: each of an _msearch's for its own
// search, and the _msearch's for the whole.
TEST_F(ServerScatteredApi, TookIsTheSearchsTime) {
  fill("mail");
  a.shard_nodes.before_gather = [&](const std::string&) { a.time.at += std::chrono::milliseconds(40); };
  const auto found = call(a, {"mail", "_search"}, kAll);
  ASSERT_EQ(found.status, Status::ok);
  EXPECT_EQ(number(found.body->at("took")), 40u);
  const auto several = call(a, {"mail", "_msearch"}, "{}\n" + kAll + "\n{}\n" + kAll + "\n");
  ASSERT_EQ(several.status, Status::ok);
  EXPECT_EQ(number(several.body->at("took")), 80u);
  for (const auto& response : several.body->at("responses").as_array()) EXPECT_EQ(number(response.at("took")), 40u);
}

// Searches answered at once must not each deepen the stack.
TEST_F(ServerScatteredApi, AnswersAVeryLongMsearch) {
  ASSERT_EQ(call(b, {"empty"}, "", {}, Verb::put).status, Status::ok);
  std::string body;
  for (int i = 0; i < 20000; ++i) body += "{}\n{\"size\": 0}\n";
  const auto reply = call(b, {"empty", "_msearch"}, body);
  ASSERT_EQ(reply.status, Status::ok);
  EXPECT_EQ(reply.body->at("responses").as_array().size(), 20000u);
}
