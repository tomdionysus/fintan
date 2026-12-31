//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/beast/http/verb.hpp>
#include <boost/json/serialize.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fintan/store/store.h"
#include "fintan/test/api_node.h"
#include "fintan/test/fake_store.h"
#include "server/access.h"
#include "server/api.h"

// _cluster/health and the _cat endpoints through the API: the colour, the waits, what each table holds, and what a caller
// who may see only some indexes is told.

using dannan::http::Status;
using dannan::http::Verb;
using fintan::server::Access;
using fintan::server::ApiReply;
using fintan::server::ApiRequest;
using fintan::test::ApiNode;
using fintan::test::FakeCluster;
using fintan::test::FakePeers;
namespace json = dannan::json;
namespace server = fintan::server;

namespace {

using Path = std::vector<std::string>;
using Query = std::vector<std::pair<std::string, std::string>>;

// A node "a" whose cluster keeps `copies` of each object (storage.copies).
struct HealthOf : testing::Test {
  explicit HealthOf(std::size_t copies) : node{documents, space, "a", keeping(copies), &peers} {}

  static server::ApiOptions keeping(std::size_t copies) {
    server::ApiOptions options;
    options.copies = copies;
    return options;
  }

  FakeCluster documents, space;
  FakePeers peers;
  ApiNode node;
  std::optional<ApiReply> reply;
  const Access reader{"bob", {{.indices = {"log-*"}, .privileges = {server::Privilege::read}}}};

  // The answer when it is given at once; `reply` holds it, then or later.
  std::optional<ApiReply> call(Path segments, const Query& query = {}, const Access& access = Access::everything(), Verb method = Verb::get,
                               std::string body = "") {
    ApiRequest request;
    request.method = method;
    request.segments = std::move(segments);
    for (const auto& [name, value] : query) request.query.emplace(name, value);
    request.body = std::move(body);
    request.access = access;
    request.wants_json = wants_json;
    reply.reset();
    node.api.handle(request, [&](ApiReply given) {
      EXPECT_FALSE(reply) << "answered twice";
      reply = std::move(given);
    });
    return reply;
  }

  json::value health(Path names = {}, const Query& query = {}, const Access& access = Access::everything(), Status status = Status::ok) {
    Path path{"_cluster", "health"};
    path.insert(path.end(), names.begin(), names.end());
    const auto got = call(path, query, access);
    EXPECT_TRUE(got && got->body);
    if (!got || !got->body) return {};
    EXPECT_EQ(got->status, status) << boost::json::serialize(*got->body);
    return *got->body;
  }

  std::string cat(Path path, const Query& query = {}, const Access& access = Access::everything()) {
    path.insert(path.begin(), "_cat");
    const auto got = call(path, query, access);
    EXPECT_TRUE(got);
    if (!got) return "<no answer>";
    if (got->text) return *got->text;
    return got->body ? error(*got) : "<empty>";
  }

  static std::string error(const ApiReply& given) {
    const auto* found = given.body && given.body->is_object() ? given.body->as_object().if_contains("error") : nullptr;
    if (found == nullptr) return "<no error>";
    return std::string(found->is_string() ? found->as_string() : found->at("type").as_string());
  }

  void create(const std::string& index, int shards = 1) {
    ASSERT_EQ(call({index}, {}, Access::everything(), Verb::put, R"({"settings": {"number_of_shards": )" + std::to_string(shards) + "}}")->status, Status::ok);
  }

  // log-a with two documents in two shards, log-b empty, and "other".
  void three() {
    create("log-a", 2);
    create("log-b");
    create("other");
    for (const auto* id : {"1", "2"}) ASSERT_EQ(call({"log-a", "_doc", id}, {}, Access::everything(), Verb::put, "{\"n\": 1}")->status, Status::created);
    node.indexes.tick(0);
    node.indexes.tick(2000);
    node.api.tick(2000);
  }

  // An index whose record is not of its format.
  void spoil(const std::string& index) {
    node.space.commit({{.kind = fintan::store::RegisterOp::Kind::put, .key = "/index/" + index, .value = "not a record", .refs = {}}});
  }

  bool wants_json = false;
};

// One copy, as a cluster of one keeps (storage.copies: 1).
struct Health : HealthOf {
  Health() : HealthOf(1) {}
};

// Three copies (storage.copies: 3), over this node and two others.
struct Copies : HealthOf {
  Copies() : HealthOf(3) {
    for (const auto* id : {"b", "c"}) join(id);
  }

  void join(const std::string& id) {
    peers.nodes[id] = [](const ApiRequest&, const std::function<void(ApiReply)>&) {};
  }
};

}  // namespace

TEST_F(Health, IsGreenWhenEveryIndexCanBeRead) {
  EXPECT_EQ(health(), *json::parse(R"({"cluster_name": "fintan", "status": "green", "timed_out": false, "number_of_nodes": 1, "number_of_data_nodes": 1,
    "active_primary_shards": 0, "active_shards": 0, "relocating_shards": 0, "initializing_shards": 0, "unassigned_shards": 0,
    "delayed_unassigned_shards": 0, "number_of_pending_tasks": 0, "number_of_in_flight_fetch": 0, "task_max_waiting_in_queue_millis": 0,
    "active_shards_percent_as_number": 100.0})"));
  three();
  const auto all = health();
  EXPECT_EQ(all.at("status"), "green");
  EXPECT_EQ(all.at("active_shards"), 4);
  EXPECT_FALSE(all.as_object().contains("indices"));
  EXPECT_EQ(health({"log-*"}).at("active_shards"), 3);
  EXPECT_EQ(health({"log-*,-log-a"}).at("active_shards"), 1);
  EXPECT_EQ(health({"none-*"}).at("status"), "green");

  EXPECT_EQ(health({"log-a"}, {{"level", "indices"}}).at("indices"),
            *json::parse(R"({"log-a": {"status": "green", "number_of_shards": 2, "number_of_replicas": 0, "active_primary_shards": 2, "active_shards": 2,
              "relocating_shards": 0, "initializing_shards": 0, "unassigned_shards": 0}})"));
  EXPECT_EQ(health({"log-b"}, {{"level", "shards"}}).at("indices").at("log-b").at("shards"),
            *json::parse(R"({"0": {"status": "green", "primary_active": true, "active_shards": 1, "relocating_shards": 0, "initializing_shards": 0,
              "unassigned_shards": 0}})"));
}

// Elasticsearch's yellow: every primary placed, some replica not. Each shard here is a primary and R-1 replicas, placed on as
// many members as host DATA.
TEST_F(Copies, IsYellowWhileFewerMembersHostDataThanTheCopiesKept) {
  three();
  auto all = health();
  EXPECT_EQ(all.at("status"), "green");
  EXPECT_EQ(all.at("number_of_nodes"), 3);
  EXPECT_EQ(all.at("number_of_data_nodes"), 3);
  EXPECT_EQ(all.at("active_primary_shards"), 4);
  EXPECT_EQ(all.at("active_shards"), 12);
  EXPECT_EQ(all.at("unassigned_shards"), 0);
  EXPECT_EQ(health({"log-a"}, {{"level", "indices"}}).at("indices"),
            *json::parse(R"({"log-a": {"status": "green", "number_of_shards": 2, "number_of_replicas": 2, "active_primary_shards": 2, "active_shards": 6,
              "relocating_shards": 0, "initializing_shards": 0, "unassigned_shards": 0}})"));
  EXPECT_EQ(cat({"indices", "log-a"}, {{"h", "health,index,pri,rep"}}), "green log-a 2 2\n");
  EXPECT_EQ(call({"log-a"})->body->at("log-a").at("settings").at("index").at("number_of_replicas"), "2");

  // A member gone: one replica of each shard has nowhere to be.
  peers.nodes.erase("c");
  all = health({}, {{"level", "shards"}});
  EXPECT_EQ(all.at("status"), "yellow");
  EXPECT_EQ(all.at("number_of_data_nodes"), 2);
  EXPECT_EQ(all.at("active_primary_shards"), 4);
  EXPECT_EQ(all.at("active_shards"), 8);
  EXPECT_EQ(all.at("unassigned_shards"), 4);
  EXPECT_EQ(all.at("active_shards_percent_as_number"), 66.6);
  EXPECT_EQ(all.at("indices").at("log-b").at("status"), "yellow");
  EXPECT_EQ(all.at("indices").at("log-b").at("shards"),
            *json::parse(R"({"0": {"status": "yellow", "primary_active": true, "active_shards": 2, "relocating_shards": 0, "initializing_shards": 0,
              "unassigned_shards": 1}})"));
  EXPECT_EQ(cat({"health"}, {{"h", "status,node.data,shards,pri,unassign,active_shards_percent"}}), "yellow 2 8 4 4 66.6%\n");
  EXPECT_EQ(cat({"indices"}, {{"health", "yellow"}, {"h", "index"}}), "log-a\nlog-b\nother\n");
  EXPECT_EQ(cat({"indices"}, {{"health", "green"}, {"h", "index"}}), "");

  // Yellow meets a wait for yellow; a wait for green stands until the member is back.
  EXPECT_EQ(health({}, {{"wait_for_status", "yellow"}}).at("status"), "yellow");
  EXPECT_EQ(health({}, {{"wait_for_active_shards", "8"}}).at("status"), "yellow");
  EXPECT_FALSE(call({"_cluster", "health"}, {{"wait_for_status", "green"}, {"timeout", "10s"}}));
  node.api.tick(1000);
  EXPECT_FALSE(reply);
  join("c");
  node.api.tick(2000);
  ASSERT_TRUE(reply && reply->body);
  EXPECT_EQ(reply->status, Status::ok);
  EXPECT_EQ(reply->body->at("status"), "green");

  // Two gone: the primaries alone.
  peers.nodes.erase("b");
  peers.nodes.erase("c");
  all = health();
  EXPECT_EQ(all.at("status"), "yellow");
  EXPECT_EQ(all.at("active_shards"), 4);
  EXPECT_EQ(all.at("unassigned_shards"), 8);
  EXPECT_EQ(cat({"health"}, {{"h", "status,shards,unassign,active_shards_percent"}}), "yellow 4 8 33.3%\n");
  // An unreadable index is still red over yellow.
  spoil("broken");
  EXPECT_EQ(health().at("status"), "red");
}

TEST_F(Health, AnUnreadableIndexIsRedAndDoesNotFailTheAnswer) {
  three();
  spoil("broken");
  const auto all = health({}, {{"level", "indices"}});
  EXPECT_EQ(all.at("status"), "red");
  EXPECT_EQ(all.at("active_shards"), 4);
  EXPECT_EQ(all.at("unassigned_shards"), 1);
  EXPECT_EQ(all.at("active_shards_percent_as_number"), 80.0);
  EXPECT_EQ(all.at("indices").at("broken").at("status"), "red");
  EXPECT_EQ(all.at("indices").at("log-a").at("status"), "green");
  EXPECT_EQ(health({"log-*"}).at("status"), "green");
  EXPECT_EQ(health({"broken"}).at("status"), "red");

  EXPECT_EQ(cat({"indices"}, {{"health", "red"}, {"h", "health,index,pri,docs.count"}}), "red broken  \n");
  EXPECT_EQ(cat({"shards", "broken"}, {{"h", "index,shard,state"}}), "broken  UNASSIGNED\n");
  EXPECT_EQ(cat({"health"}, {{"h", "status,shards,unassign,active_shards_percent"}}), "red 4 1 80.0%\n");
  EXPECT_EQ(cat({"count"}), "unavailable_shards_exception");  // not a sum that leaves it out
  EXPECT_EQ(cat({"count", "log-a"}, {{"h", "count"}}), "2\n");
}

TEST_F(Health, WaitsForAColourUntilItStands) {
  three();
  EXPECT_EQ(health({}, {{"wait_for_status", "yellow"}}).at("status"), "green");
  spoil("broken");
  EXPECT_EQ(health({}, {{"wait_for_status", "red"}}).at("status"), "red");
  EXPECT_FALSE(call({"_cluster", "health"}, {{"wait_for_status", "green"}, {"timeout", "10s"}}));
  EXPECT_EQ(node.api.waiting(), 1u);
  node.api.tick(5000);
  EXPECT_FALSE(reply);
  node.space.commit({{.kind = fintan::store::RegisterOp::Kind::remove, .key = "/index/broken", .value = {}, .refs = {}}});
  node.api.tick(5100);  // looked at too lately
  EXPECT_FALSE(reply);
  node.api.tick(5500);
  ASSERT_TRUE(reply);
  EXPECT_EQ(reply->status, Status::ok);
  EXPECT_EQ(reply->body->at("status"), "green");
  EXPECT_EQ(reply->body->at("timed_out"), false);
  EXPECT_EQ(node.api.waiting(), 0u);
}

TEST_F(Health, AWaitPastItsTimeoutIsA408) {
  three();
  EXPECT_FALSE(call({"_cluster", "health"}, {{"wait_for_nodes", ">=2"}, {"timeout", "1s"}}));
  node.api.tick(5000);
  node.api.tick(5999);
  EXPECT_FALSE(reply);
  node.api.tick(6000);
  ASSERT_TRUE(reply);
  EXPECT_EQ(reply->status, Status::request_timeout);
  EXPECT_EQ(reply->body->at("timed_out"), true);
  EXPECT_EQ(reply->body->at("status"), "green");
  EXPECT_EQ(reply->body->at("active_shards"), 4);

  // No timeout to wait: answered at once, either way.
  EXPECT_EQ(health({}, {{"wait_for_active_shards", "5"}, {"timeout", "0"}}, Access::everything(), Status::request_timeout).at("timed_out"), true);
  EXPECT_EQ(health({}, {{"wait_for_active_shards", "4"}, {"timeout", "0"}}).at("timed_out"), false);
  EXPECT_EQ(health({}, {{"wait_for_active_shards", "all"}, {"timeout", "0"}}).at("timed_out"), false);
}

TEST_F(Health, WaitsForNodes) {
  EXPECT_FALSE(call({"_cluster", "health"}, {{"wait_for_nodes", "ge(2)"}}));
  node.api.tick(0);
  EXPECT_FALSE(reply);
  peers.nodes["b"] = nullptr;
  node.api.tick(500);
  ASSERT_TRUE(reply);
  EXPECT_EQ(reply->body->at("number_of_nodes"), 2);
  for (const auto* met : {"2", ">=2", "<=2", ">1", "<3", "le(2)", "gt(1)", "lt(3)"})
    EXPECT_EQ(health({}, {{"wait_for_nodes", met}}).at("timed_out"), false) << met;
  for (const auto* unmet : {"1", ">=3", "<=1", ">2", "<2"})
    EXPECT_EQ(health({}, {{"wait_for_nodes", unmet}, {"timeout", "0"}}, Access::everything(), Status::request_timeout).at("timed_out"), true) << unmet;
}

TEST_F(Health, AMissingIndexNamedOutrightIsWaitedForAndRedMeanwhile) {
  EXPECT_EQ(health({"soon"}, {{"timeout", "0"}}, Access::everything(), Status::request_timeout).at("status"), "red");
  std::optional<ApiReply> waited;
  ApiRequest request;
  request.segments = {"_cluster", "health", "soon"};
  request.access = Access::everything();
  node.api.handle(request, [&](ApiReply given) { waited = std::move(given); });
  EXPECT_FALSE(waited);
  create("soon");
  node.api.tick(0);
  ASSERT_TRUE(waited);
  EXPECT_EQ(waited->body->at("status"), "green");
}

TEST_F(Health, RefusesWhatItCannotRead) {
  for (const Query& query :
       {Query{{"level", "planet"}}, Query{{"wait_for_status", "blue"}}, Query{{"wait_for_nodes", "some"}}, Query{{"wait_for_nodes", "ge(2"}},
        Query{{"wait_for_active_shards", "-1"}}, Query{{"timeout", "5"}}, Query{{"timeout", "s"}}, Query{{"nonsense", "1"}}}) {
    const auto got = call({"_cluster", "health"}, query);
    ASSERT_TRUE(got) << query[0].first;
    EXPECT_EQ(got->status, Status::bad_request) << query[0].first;
    EXPECT_EQ(error(*got), "illegal_argument_exception") << query[0].first;
  }
  EXPECT_EQ(node.api.waiting(), 0u);
  EXPECT_EQ(cat({"indices"}, {{"format", "yaml"}}), "illegal_argument_exception");
  EXPECT_EQ(cat({"indices"}, {{"s", "nonsense"}}), "illegal_argument_exception");
  EXPECT_EQ(cat({"indices"}, {{"ts", "false"}}), "illegal_argument_exception");
  EXPECT_EQ(cat({"indices", "none"}), "index_not_found_exception");
  EXPECT_EQ(cat({"recovery"}), "no handler found for uri [/_cat/recovery] and method [GET]");
  EXPECT_EQ(cat({"nodes", "a"}), "no handler found for uri [/_cat/nodes/a] and method [GET]");
}

TEST_F(Health, TellsACallerOfTheIndexesItMaySeeAlone) {
  three();
  spoil("broken");
  const auto seen = health({}, {{"level", "indices"}}, reader);
  EXPECT_EQ(seen.at("status"), "green");
  EXPECT_EQ(seen.at("indices").as_object().size(), 2u);
  EXPECT_EQ(call({"_cluster", "health", "other"}, {}, reader)->status, Status::forbidden);
  EXPECT_EQ(call({"_cluster", "health", "missing"}, {}, reader)->status, Status::forbidden);
  EXPECT_EQ(cat({"indices"}, {{"h", "i"}}, reader), "log-a\nlog-b\n");
  EXPECT_EQ(cat({"shards"}, {{"h", "i,s"}}, reader), "log-a 0\nlog-a 1\nlog-b 0\n");
  EXPECT_EQ(cat({"count"}, {{"h", "count"}}, reader), "2\n");
  EXPECT_EQ(cat({"health"}, {{"h", "st,pri"}}, reader), "green 3\n");
  EXPECT_EQ(cat({"indices", "other"}, {}, reader), "security_exception");
}

TEST_F(Health, CatGivesEachTable) {
  three();
  EXPECT_EQ(cat({}).substr(0, 20), "=^.^=\n/_cat/aliases\n");
  EXPECT_EQ(cat({"health"}, {{"v", ""}}),
            "     epoch timestamp cluster status node.total node.data shards pri relo init unassign pending_tasks max_task_wait_time active_shards_percent\n"
            "1700000000 22:13:20  fintan  green           1         1      4   4    0    0        0             0 -                  100.0%\n");
  EXPECT_EQ(cat({"health"}, {{"ts", "false"}}).substr(0, 12), "fintan green");
  EXPECT_EQ(cat({"count"}), "1700000000 22:13:20 2\n");
  EXPECT_EQ(cat({"indices", "log-*"}, {{"h", "health,status,index,uuid,pri,rep,docs.count,docs.deleted"}}),
            "green open log-a 1 2 0 2 0\n"
            "green open log-b 1 1 0 0 0\n");
  EXPECT_EQ(cat({"indices"}, {{"h", "index"}, {"s", "docs.count:desc,index:desc"}}), "log-a\nother\nlog-b\n");
  EXPECT_EQ(cat({"indices", "log-b"}, {{"h", "ss"}}), "0b\n");
  // This node writes log-a alone.
  EXPECT_EQ(cat({"shards", "log-*"}, {{"h", "index,shard,prirep,state,ip,id,node"}}),
            "log-a 0 p STARTED host-a a fintand\n"
            "log-a 1 p STARTED host-a a fintand\n"
            "log-b 0 p STARTED          \n");
  peers.nodes["node-b"] = nullptr;
  EXPECT_EQ(cat({"nodes"}),
            "host-a      d - fintand\n"
            "host-node-b d - node-b\n");
  EXPECT_EQ(cat({"nodes"}, {{"h", "id"}}), "a\nnode\n");
  EXPECT_EQ(cat({"nodes"}, {{"h", "id"}, {"full_id", "true"}}), "a\nnode-b\n");
  EXPECT_EQ(cat({"aliases"}), "");
  EXPECT_EQ(cat({"aliases", "x"}), "");
  EXPECT_EQ(cat({"count"}, {{"help", ""}}).substr(0, 6), "epoch ");
}

TEST_F(Health, CatGivesJsonWhenAskedByFormatOrAccept) {
  three();
  const auto expected = *json::parse(R"([{"index": "log-a", "docs.count": "2"}, {"index": "log-b", "docs.count": "0"}])");
  const Query columns{{"h", "index,docs.count"}};
  const auto asked = call({"_cat", "indices", "log-*"}, {{"h", "index,docs.count"}, {"format", "json"}});
  ASSERT_TRUE(asked && asked->body);
  EXPECT_FALSE(asked->text);
  EXPECT_EQ(*asked->body, expected);
  wants_json = true;
  const auto accepted = call({"_cat", "indices", "log-*"}, columns);
  ASSERT_TRUE(accepted && accepted->body);
  EXPECT_EQ(*accepted->body, expected);
  // format is the stronger.
  EXPECT_EQ(cat({"indices", "log-*"}, {{"h", "index"}, {"format", "text"}}), "log-a\nlog-b\n");
  const auto none = call({"_cat", "aliases"});
  ASSERT_TRUE(none && none->body);
  EXPECT_EQ(*none->body, json::value(json::array{}));
}
