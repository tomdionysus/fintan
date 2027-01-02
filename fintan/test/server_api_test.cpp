//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/beast/http/verb.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/test/api_node.h"
#include "fintan/test/fake_store.h"
#include "server/access.h"
#include "server/api.h"

// fintand's index and document APIs, apart from HTTP: each request as Elasticsearch's documentation shows it, and the
// answer in Elasticsearch's shapes, over the fake store with the decoder wired as the root wires it.

using dannan::http::Status;
using dannan::http::Verb;
using fintan::server::Api;
using fintan::server::ApiOptions;
using fintan::server::ApiReply;
using fintan::server::ApiRequest;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace json = dannan::json;
namespace server = fintan::server;

namespace {

using Node = fintan::test::ApiNode;

std::vector<std::string> split(std::string_view path) {
  std::vector<std::string> out;
  std::size_t at = 0;
  while (at < path.size()) {
    const auto slash = path.find('/', at);
    const auto end = slash == std::string_view::npos ? path.size() : slash;
    if (end > at) out.emplace_back(path.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

ApiRequest request(Verb method, std::string_view target, std::string body = "") {
  ApiRequest out;
  out.method = method;
  const auto question = target.find('?');
  out.segments = split(target.substr(0, question));
  if (question != std::string_view::npos) {
    std::string_view rest = target.substr(question + 1);
    while (!rest.empty()) {
      const auto amp = rest.find('&');
      const auto item = rest.substr(0, amp);
      const auto eq = item.find('=');
      out.query.emplace(std::string(item.substr(0, eq)), eq == std::string_view::npos ? "" : std::string(item.substr(eq + 1)));
      rest = amp == std::string_view::npos ? std::string_view() : rest.substr(amp + 1);
    }
  }
  out.body = std::move(body);
  out.access = server::Access::everything();
  return out;
}

// Where an answer lands: held by the callback, so one given after the call returns (a refresh=wait_for at a later
// tick) lands in a live slot, not in the call's ended frame (Valgrind, 2026-12-25).
struct Slot {
  std::optional<ApiReply> reply;
  bool answered = false;
};

Api::Respond into(const std::shared_ptr<Slot>& slot) {
  return [slot](ApiReply reply) {
    EXPECT_FALSE(slot->answered) << "answered twice";
    slot->answered = true;
    slot->reply = std::move(reply);
  };
}

// The answer given within handle(); none when it waits.
std::optional<ApiReply> call(Api& api, Verb method, std::string_view target, std::string body = "") {
  const auto slot = std::make_shared<Slot>();
  api.handle(request(method, target, std::move(body)), into(slot));
  return std::exchange(slot->reply, std::nullopt);
}

// The same, from a caller with these grants alone; every request here is answered at once.
ApiReply call_as(const server::Access& access, Api& api, Verb method, std::string_view target, std::string body = "") {
  auto asked = request(method, target, std::move(body));
  asked.access = access;
  const auto slot = std::make_shared<Slot>();
  api.handle(asked, into(slot));
  EXPECT_TRUE(slot->reply) << target;
  return std::exchange(slot->reply, std::nullopt).value_or(ApiReply{});
}

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

std::string error_type(const ApiReply& reply) {
  if (!reply.body || !reply.body->is_object()) return "<no body>";
  const auto* error = reply.body->as_object().if_contains("error");
  if (error == nullptr) return "<no error>";
  if (error->is_string()) return std::string(error->as_string());
  return std::string(error->at("type").as_string());
}

std::string text(const json::value& value, std::string_view key) { return std::string(value.at(key).as_string()); }

std::int64_t number(const json::value& value, std::string_view key) { return value.at(key).to_number<std::int64_t>(); }

}  // namespace

TEST(ServerApi, TheRootAnswersAsElasticsearch) {
  FakeCluster documents, space;
  Node a(documents, space, "a",
         ApiOptions{.node_name = "n1", .cluster_name = "c1", .cluster_uuid = "u1", .shards = 1, .bulk_items = 10, .refresh_wait_ms = 100});
  const auto root = call(a.api, Verb::get, "/");
  ASSERT_TRUE(root && root->body);
  EXPECT_EQ(root->status, Status::ok);
  EXPECT_EQ(text(*root->body, "name"), "n1");
  EXPECT_EQ(text(*root->body, "cluster_name"), "c1");
  EXPECT_EQ(text(*root->body, "cluster_uuid"), "u1");
  EXPECT_EQ(text(root->body->at("version"), "number"), "8.15.0");
  EXPECT_EQ(text(root->body->at("version"), "build_flavor"), "default");
  const auto head = call(a.api, Verb::head, "/");
  ASSERT_TRUE(head);
  EXPECT_EQ(head->status, Status::ok);
  EXPECT_FALSE(head->body);

  const auto unknown = call(a.api, Verb::get, "/_nodes/stats");
  ASSERT_TRUE(unknown);
  EXPECT_EQ(unknown->status, Status::bad_request);
  EXPECT_EQ(error_type(*unknown), "no handler found for uri [/_nodes/stats] and method [GET]");
}

TEST(ServerApi, CreatesShowsAndDropsAnIndex) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  const auto created = call(a.api, Verb::put, "/mail", R"({"settings": {"number_of_shards": 2, "number_of_replicas": 1},
    "mappings": {"properties": {"subject": {"type": "text"}, "from": {"type": "keyword"}}}})");
  ASSERT_TRUE(created && created->body);
  EXPECT_EQ(created->status, Status::ok);
  EXPECT_EQ(*created->body, parsed(R"({"acknowledged": true, "shards_acknowledged": true, "index": "mail"})"));
  EXPECT_EQ(a.indexes.status("mail")->shards.size(), 2u);

  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail")), "resource_already_exists_exception");
  EXPECT_EQ(call(a.api, Verb::put, "/mail")->status, Status::bad_request);
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/Mail")), "invalid_index_name_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/other", R"({"settings": {"analysis": {}}})")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/other", R"({"mappings": {"properties": {"x": {"type": "geo_point"}}}})")), "mapper_parsing_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/other", R"({"aliases": {"x": {}}})")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/other", "{not json")), "x_content_parse_exception");
  EXPECT_FALSE(a.indexes.schema("other"));

  const auto shown = call(a.api, Verb::get, "/mail");
  ASSERT_TRUE(shown && shown->body);
  EXPECT_EQ(shown->body->at("mail").at("mappings"), parsed(R"({"properties": {"from": {"type": "keyword"}, "subject": {"type": "text"}}})"));
  EXPECT_EQ(text(shown->body->at("mail").at("settings").at("index"), "number_of_shards"), "2");
  EXPECT_EQ(call(a.api, Verb::head, "/mail")->status, Status::ok);
  EXPECT_EQ(call(a.api, Verb::head, "/none")->status, Status::not_found);
  const auto missing = call(a.api, Verb::get, "/none");
  EXPECT_EQ(missing->status, Status::not_found);
  EXPECT_EQ(error_type(*missing), "index_not_found_exception");

  a.api.handle(request(Verb::put, "/mail/_doc/1", R"({"subject": "hello"})"), [](ApiReply) {});
  const auto dropped = call(a.api, Verb::delete_, "/mail");
  EXPECT_EQ(*dropped->body, parsed(R"({"acknowledged": true})"));
  EXPECT_EQ(error_type(*call(a.api, Verb::delete_, "/mail")), "index_not_found_exception");
  EXPECT_EQ(call(a.api, Verb::get, "/mail")->status, Status::not_found);

  // Created again, it holds none of the earlier index's documents, and its log starts again.
  const auto again = call(a.api, Verb::put, "/mail/_doc/2", R"({"n": 1})");
  EXPECT_EQ(number(*again->body, "_seq_no"), 1);
  EXPECT_EQ(call(a.api, Verb::get, "/mail/_doc/1")->status, Status::not_found);
}

TEST(ServerApi, AMappingGrowsAndRefusesAChange) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mail", R"({"mappings": {"properties": {"subject": {"type": "text"}}}})");
  const auto put = call(a.api, Verb::put, "/mail/_mapping", R"({"properties": {"n": {"type": "long"}}})");
  EXPECT_EQ(*put->body, parsed(R"({"acknowledged": true})"));
  const auto shown = call(a.api, Verb::get, "/mail/_mapping");
  EXPECT_EQ(*shown->body, parsed(R"({"mail": {"mappings": {"properties": {"n": {"type": "long"}, "subject": {"type": "text"}}}}})"));
  EXPECT_TRUE(a.indexes.schema("mail")->find("n"));

  const auto changed = call(a.api, Verb::put, "/mail/_mapping", R"({"properties": {"n": {"type": "keyword"}}})");
  EXPECT_EQ(changed->status, Status::bad_request);
  EXPECT_EQ(error_type(*changed), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/none/_mapping", R"({"properties": {}})")), "index_not_found_exception");

  call(a.api, Verb::put, "/news");
  const auto all = call(a.api, Verb::get, "/_mapping");
  EXPECT_EQ(*all->body, parsed(R"({"mail": {"mappings": {"properties": {"n": {"type": "long"}, "subject": {"type": "text"}}}},
                                   "news": {"mappings": {"properties": {}}}})"));
}

TEST(ServerApi, IndexesGetsAndDeletesADocument) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  const auto created = call(a.api, Verb::put, "/mail/_doc/1", R"({"title": "hi"})");  // the index made on the way
  ASSERT_TRUE(created && created->body);
  EXPECT_EQ(created->status, Status::created);
  EXPECT_EQ(*created->body, parsed(R"({"_index": "mail", "_id": "1", "_version": 1, "result": "created",
    "_shards": {"total": 1, "successful": 1, "failed": 0}, "_seq_no": 1, "_primary_term": 1})"));
  EXPECT_EQ(call(a.api, Verb::get, "/mail/_mapping")->body->at("mail").at("mappings"),
            parsed(R"({"properties": {"title": {"type": "text", "fields": {"keyword": {"type": "keyword", "ignore_above": 256}}}}})"));

  const auto updated = call(a.api, Verb::post, "/mail/_doc/1", R"({"title": "hi again"})");
  EXPECT_EQ(updated->status, Status::ok);
  EXPECT_EQ(text(*updated->body, "result"), "updated");
  EXPECT_EQ(number(*updated->body, "_version"), 2);

  const auto got = call(a.api, Verb::get, "/mail/_doc/1");
  EXPECT_EQ(*got->body, parsed(R"({"_index": "mail", "_id": "1", "_version": 2, "_seq_no": 2, "_primary_term": 1, "found": true,
    "_source": {"title": "hi again"}})"));
  EXPECT_EQ(*call(a.api, Verb::get, "/mail/_doc/1?_source=false")->body,
            parsed(R"({"_index": "mail", "_id": "1", "_version": 2, "_seq_no": 2, "_primary_term": 1, "found": true})"));
  EXPECT_EQ(*call(a.api, Verb::get, "/mail/_source/1")->body, parsed(R"({"title": "hi again"})"));
  EXPECT_EQ(call(a.api, Verb::head, "/mail/_doc/1")->status, Status::ok);
  const auto none = call(a.api, Verb::get, "/mail/_doc/2");
  EXPECT_EQ(none->status, Status::not_found);
  EXPECT_EQ(*none->body, parsed(R"({"_index": "mail", "_id": "2", "found": false})"));
  EXPECT_EQ(call(a.api, Verb::head, "/mail/_doc/2")->status, Status::not_found);
  EXPECT_EQ(error_type(*call(a.api, Verb::get, "/none/_doc/1")), "index_not_found_exception");

  // Conditions.
  EXPECT_EQ(call(a.api, Verb::put, "/mail/_doc/1?op_type=create", "{}")->status, Status::conflict);
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_create/1", "{}")), "version_conflict_engine_exception");
  EXPECT_EQ(call(a.api, Verb::put, "/mail/_doc/1?if_seq_no=1&if_primary_term=1", "{}")->status, Status::conflict);
  EXPECT_EQ(call(a.api, Verb::put, "/mail/_doc/1?if_seq_no=2&if_primary_term=1", R"({"title": "third"})")->status, Status::ok);
  EXPECT_EQ(call(a.api, Verb::post, "/mail/_create/9", R"({"title": "new"})")->status, Status::created);

  // Refused requests.
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1?version=3", "{}")), "action_request_validation_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1?bogus=1", "{}")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1", "[1]")), "document_parsing_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1", "{")), "x_content_parse_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1", R"({"_id": "x"})")), "document_parsing_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/mail/_doc/1?if_seq_no=x&if_primary_term=1", "{}")), "illegal_argument_exception");

  // A generated id.
  const auto generated = call(a.api, Verb::post, "/mail/_doc", R"({"title": "anonymous"})");
  EXPECT_EQ(generated->status, Status::created);
  EXPECT_EQ(text(*generated->body, "_id"), "id-1");

  const auto deleted = call(a.api, Verb::delete_, "/mail/_doc/1");
  EXPECT_EQ(deleted->status, Status::ok);
  EXPECT_EQ(text(*deleted->body, "result"), "deleted");
  EXPECT_EQ(number(*deleted->body, "_version"), 4);
  const auto gone = call(a.api, Verb::delete_, "/mail/_doc/1");
  EXPECT_EQ(gone->status, Status::not_found);
  EXPECT_EQ(text(*gone->body, "result"), "not_found");
  EXPECT_EQ(error_type(*call(a.api, Verb::delete_, "/none/_doc/1")), "index_not_found_exception");
}

TEST(ServerApi, AGetGivesTheSourceFieldsAskedFor) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mail/_doc/1", R"({"title": "hi", "from": {"name": "ann", "box": "x"}, "n": 1})");
  const auto source = [&](const std::string& query) { return call(a.api, Verb::get, "/mail/_doc/1?" + query)->body->at("_source"); };
  EXPECT_EQ(source("_source"), parsed(R"({"title": "hi", "from": {"name": "ann", "box": "x"}, "n": 1})"));
  EXPECT_EQ(source("_source=title,n"), parsed(R"({"title": "hi", "n": 1})"));
  EXPECT_EQ(source("_source_includes=from&_source_excludes=*.box"), parsed(R"({"from": {"name": "ann"}})"));
  EXPECT_EQ(*call(a.api, Verb::get, "/mail/_source/1?_source_excludes=from,n")->body, parsed(R"({"title": "hi"})"));
}

TEST(ServerApi, AnMgetAnswersEachDocumentByItself) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mail/_doc/1", R"({"title": "hi", "n": 1})");
  call(a.api, Verb::put, "/mail/_doc/2", R"({"title": "ho", "n": 2})");
  call(a.api, Verb::put, "/news/_doc/1", R"({"title": "late"})");

  const auto listed = call(a.api, Verb::post, "/mail/_mget?_source=n", R"({"ids": ["2", 1, "9"]})");
  ASSERT_TRUE(listed);
  EXPECT_EQ(listed->status, Status::ok);
  EXPECT_EQ(*listed->body, parsed(R"({"docs": [
    {"_index": "mail", "_id": "2", "_version": 1, "_seq_no": 2, "_primary_term": 1, "found": true, "_source": {"n": 2}},
    {"_index": "mail", "_id": "1", "_version": 1, "_seq_no": 1, "_primary_term": 1, "found": true, "_source": {"n": 1}},
    {"_index": "mail", "_id": "9", "found": false}]})"));

  const auto mixed = call(a.api, Verb::get, "/_mget", R"({"docs": [{"_index": "news", "_id": "1", "_source": false}, {"_index": "none", "_id": "1"},
    {"_index": "mail", "_id": "1", "_source": {"excludes": ["n"]}}, {"_index": "mail", "_id": "1", "_source": ["n"]}]})");
  const auto& docs = mixed->body->at("docs").as_array();
  ASSERT_EQ(docs.size(), 4u);
  EXPECT_TRUE(docs[0].at("found").as_bool());
  EXPECT_FALSE(docs[0].as_object().contains("_source"));
  EXPECT_EQ(text(docs[1].at("error"), "type"), "index_not_found_exception");
  EXPECT_FALSE(docs[1].as_object().contains("found"));
  EXPECT_EQ(docs[2].at("_source"), parsed(R"({"title": "hi"})"));
  EXPECT_EQ(docs[3].at("_source"), parsed(R"({"n": 1})"));

  const auto refused = [&](std::string_view target, std::string body) {
    const auto reply = call(a.api, Verb::post, target, std::move(body));
    EXPECT_EQ(reply->status, Status::bad_request);
    return error_type(*reply);
  };
  EXPECT_EQ(refused("/_mget", R"({"ids": ["1"]})"), "action_request_validation_exception");
  EXPECT_EQ(refused("/mail/_mget", R"({"docs": [{"_source": true}]})"), "action_request_validation_exception");
  EXPECT_EQ(refused("/mail/_mget", R"({"docs": []})"), "action_request_validation_exception");
  EXPECT_EQ(refused("/mail/_mget", R"({"docs": [{"_id": "1", "routing": "x"}]})"), "parsing_exception");
  EXPECT_EQ(refused("/mail/_mget", R"({"ids": [["1"]]})"), "parsing_exception");
  EXPECT_EQ(refused("/mail/_mget", "{"), "x_content_parse_exception");
}

TEST(ServerApi, AnMgetIsReadInTurnsAndBounded) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .bulk_items = 3, .bulk_turn = 2});
  call(a.api, Verb::put, "/mail/_doc/1", R"({"n": 1})");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/mail/_mget", R"({"ids": ["1", "1", "1", "1"]})")), "illegal_argument_exception");
  a.holding = true;
  std::optional<ApiReply> reply;
  a.api.handle(request(Verb::post, "/mail/_mget", R"({"ids": ["1", "2", "3"]})"), [&](ApiReply given) { reply = std::move(given); });
  EXPECT_FALSE(reply);
  ASSERT_EQ(a.held.size(), 1u);
  call(a.api, Verb::put, "/mail/_doc/3", R"({"n": 3})");
  a.held.front()();
  ASSERT_TRUE(reply);
  const auto& docs = reply->body->at("docs").as_array();
  ASSERT_EQ(docs.size(), 3u);
  EXPECT_FALSE(docs[1].at("found").as_bool());
  EXPECT_TRUE(docs[2].at("found").as_bool());
}

TEST(ServerApi, AnMgetPastItsCallersBytesIsRefusedWhole) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .answer_bytes_caller = 4000, .document_bytes = 1200});
  const std::string big(1000, 'x');
  for (const auto* id : {"1", "2", "3"}) call(a.api, Verb::put, std::string("/mail/_doc/") + id, R"({"t": ")" + big + R"("})");
  const auto refused = call(a.api, Verb::post, "/mail/_mget", R"({"ids": ["1", "2", "3"]})");
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->status, Status::too_many_requests);
  EXPECT_EQ(error_type(*refused), "circuit_breaking_exception");
  // Each document's answer is held at its frame and source, 1776 bytes, or 767 without the source. What the refused one
  // held is let go: two documents fit, and three without their sources.
  const auto served = call(a.api, Verb::post, "/mail/_mget", R"({"ids": ["1", "2"]})");
  ASSERT_TRUE(served);
  EXPECT_EQ(served->status, Status::ok);
  EXPECT_EQ(served->body->at("docs").as_array().size(), 2u);
  EXPECT_EQ(call(a.api, Verb::post, "/mail/_mget?_source=false", R"({"ids": ["1", "2", "3"]})")->status, Status::ok);
}

TEST(ServerApi, AnMgetsBytesAreBoundedPerCallerPerIndexAndOverTheNode) {
  const std::string big(1000, 'x');
  // Two callers' _mgets of two documents each, read a document a turn: each holds one document's bytes when the turns
  // left are run, the first started first.
  const auto race = [&](const ApiOptions& options, std::pair<std::string, std::string> first, std::pair<std::string, std::string> second) {
    FakeCluster documents, space;
    Node a(documents, space, "a", options);
    for (const auto* index : {"mail", "news"})
      for (const auto* id : {"1", "2"}) call(a.api, Verb::put, std::string("/") + index + "/_doc/" + id, R"({"t": ")" + big + R"("})");
    a.holding = true;
    std::vector<std::optional<ApiReply>> replies(3);
    const auto start = [&](const std::string& who, const std::string& index, std::optional<ApiReply>& reply) {
      auto asked = request(Verb::post, "/" + index + "/_mget", R"({"ids": ["1", "2"]})");
      asked.access = server::Access::everything(who);
      a.api.handle(asked, [&reply](ApiReply given) { reply = std::move(given); });
    };
    start(first.first, first.second, replies[0]);
    start(second.first, second.second, replies[1]);
    start("cat", "news", replies[2]);  // on its own index, under every bound but the node's
    while (!a.held.empty()) {
      auto job = std::move(a.held.front());
      a.held.pop_front();
      job();
    }
    std::vector<Status> out;
    for (const auto& reply : replies) out.push_back(reply ? reply->status : Status::unknown);
    return out;
  };
  const auto ok = Status::ok;
  const auto refused = Status::too_many_requests;
  using Want = std::vector<Status>;
  // A document's answer is held at 1776 bytes. Per index: the first to pass 4000 bytes in mail is refused, and its bytes let go, so the other is served.
  EXPECT_EQ(race(ApiOptions{.cluster_uuid = "", .bulk_turn = 1, .answer_bytes_index = 4000, .document_bytes = 1200}, {"ann", "mail"}, {"bob", "mail"}),
            (Want{refused, ok, ok}));
  // Per caller: one caller's two _mgets are summed, over two indexes.
  EXPECT_EQ(race(ApiOptions{.cluster_uuid = "", .bulk_turn = 1, .answer_bytes_caller = 4000, .document_bytes = 1200}, {"ann", "mail"}, {"ann", "news"}),
            (Want{refused, ok, ok}));
  // Over the node: every caller's and index's together.
  EXPECT_EQ(race(ApiOptions{.cluster_uuid = "", .bulk_turn = 1, .answer_bytes_node = 6000, .document_bytes = 1200}, {"ann", "mail"}, {"bob", "news"}),
            (Want{refused, ok, ok}));
}

TEST(ServerApi, AnAnswersBoundMustAdmitTheLargestDocument) {
  FakeCluster documents, space;
  const std::uint64_t one = 1000 + server::kAnswerFrame;  // a source of document_bytes and its frame
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .answer_bytes_caller = one - 1, .document_bytes = 1000}), std::invalid_argument);
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .answer_bytes_index = one - 1, .document_bytes = 1000}), std::invalid_argument);
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .answer_bytes_node = one - 1, .document_bytes = 1000}), std::invalid_argument);
  EXPECT_NO_THROW(
      Node(documents, space, "a",
           ApiOptions{.cluster_uuid = "", .answer_bytes_caller = one, .answer_bytes_index = one, .answer_bytes_node = one, .document_bytes = 1000}));
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .search_answer_bytes_caller = one - 1, .document_bytes = 1000}),
               std::invalid_argument);
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .search_answer_bytes_index = one - 1, .document_bytes = 1000}),
               std::invalid_argument);
  EXPECT_THROW(Node(documents, space, "a", ApiOptions{.cluster_uuid = "", .search_answer_bytes_node = one - 1, .document_bytes = 1000}), std::invalid_argument);
  EXPECT_NO_THROW(Node(documents, space, "a",
                       ApiOptions{.cluster_uuid = "",
                                  .answer_bytes_caller = one,
                                  .answer_bytes_index = one,
                                  .answer_bytes_node = one,
                                  .search_answer_bytes_caller = one,
                                  .search_answer_bytes_index = one,
                                  .search_answer_bytes_node = one,
                                  .document_bytes = 1000}));
}

// Three documents in "mail", each a source of 1009 bytes: 250 words "fox", searchable.
void three_large(Node& a) {
  ASSERT_TRUE(call(a.api, Verb::put, "/mail", R"({"mappings": {"properties": {"t": {"type": "text"}}}})"));
  std::string words;
  for (int at = 0; at < 250; ++at) words += at == 0 ? "fox" : " fox";
  std::string bulk;
  for (const auto* id : {"1", "2", "3"}) bulk += std::string("{\"index\": {\"_id\": \"") + id + "\"}}\n{\"t\": \"" + words + "\"}\n";
  EXPECT_FALSE(call(a.api, Verb::post, "/mail/_bulk?refresh=wait_for", bulk));
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);
}

TEST(ServerApi, ASearchPagePastItsBytesIsRefusedWhole) {
  // A hit's answer is held at its frame and source, 1776 bytes, or 767 without the source.
  for (const auto& options : {ApiOptions{.cluster_uuid = "", .search_answer_bytes_caller = 4000, .document_bytes = 1200},
                              ApiOptions{.cluster_uuid = "", .search_answer_bytes_index = 4000, .document_bytes = 1200},
                              ApiOptions{.cluster_uuid = "", .search_answer_bytes_node = 4000, .document_bytes = 1200}}) {
    FakeCluster documents, space;
    Node a(documents, space, "a", options);
    three_large(a);
    const auto refused = call(a.api, Verb::post, "/mail/_search", R"({"query": {"match": {"t": "fox"}}})");
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->status, Status::too_many_requests);
    EXPECT_EQ(error_type(*refused), "circuit_breaking_exception");
    // What the refused page held is let go: two hits fit, and three without their sources.
    const auto two = call(a.api, Verb::post, "/mail/_search?size=2", R"({"query": {"match": {"t": "fox"}}})");
    ASSERT_TRUE(two);
    EXPECT_EQ(two->status, Status::ok);
    EXPECT_EQ(two->body->at("hits").at("hits").as_array().size(), 2u);
    EXPECT_EQ(call(a.api, Verb::post, "/mail/_search?_source=false", R"({"query": {"match": {"t": "fox"}}})")->status, Status::ok);
    // A highlight is held as it is given: the whole field, each of its 250 words marked, passes the bound in one hit.
    EXPECT_EQ(call(a.api, Verb::post, "/mail/_search?size=1&_source=false", R"({"query": {"match": {"t": "fox"}}})")->status, Status::ok);
    EXPECT_EQ(call(a.api, Verb::post, "/mail/_search?size=1&_source=false",
                   R"({"query": {"match": {"t": "fox"}}, "highlight": {"fields": {"t": {"number_of_fragments": 0}}}})")
                  ->status,
              Status::too_many_requests);
  }
}

TEST(ServerApi, AnMsearchsPagesAreHeldTogetherAndRefusedWhole) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .search_answer_bytes_caller = 4000, .document_bytes = 1200});
  three_large(a);
  // Each page of two hits fits alone, 3552 bytes; the two together do not.
  const std::string page = "{\"index\": \"mail\"}\n{\"size\": 2, \"query\": {\"match\": {\"t\": \"fox\"}}}\n";
  const auto refused = call(a.api, Verb::post, "/_msearch", page + page);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->status, Status::too_many_requests);
  EXPECT_EQ(error_type(*refused), "circuit_breaking_exception");
  const auto served = call(a.api, Verb::post, "/_msearch", page);
  ASSERT_TRUE(served);
  EXPECT_EQ(served->status, Status::ok);
  EXPECT_EQ(number(served->body->at("responses").as_array().at(0), "status"), 200);
}

TEST(ServerApi, SearchesAndMgetsHaveBudgetsOfTheirOwn) {
  const auto one = 1200 + server::kAnswerFrame;  // the least either bound may be
  {
    FakeCluster documents, space;
    Node a(documents, space, "a",
           ApiOptions{.cluster_uuid = "", .answer_bytes_caller = one, .answer_bytes_index = one, .answer_bytes_node = one, .document_bytes = 1200});
    three_large(a);
    EXPECT_EQ(call(a.api, Verb::post, "/mail/_search", R"({"query": {"match": {"t": "fox"}}})")->status, Status::ok);
  }
  {
    FakeCluster documents, space;
    Node a(
        documents, space, "a",
        ApiOptions{
            .cluster_uuid = "", .search_answer_bytes_caller = one, .search_answer_bytes_index = one, .search_answer_bytes_node = one, .document_bytes = 1200});
    three_large(a);
    EXPECT_EQ(call(a.api, Verb::post, "/mail/_mget", R"({"ids": ["1", "2", "3"]})")->status, Status::ok);
  }
}

TEST(ServerApi, AStrictMappingRefusesAnUnmappedField) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/s", R"({"mappings": {"dynamic": "strict", "properties": {"a": {"type": "keyword"}}}})");
  const auto refused = call(a.api, Verb::put, "/s/_doc/1", R"({"b": 1})");
  EXPECT_EQ(refused->status, Status::bad_request);
  EXPECT_EQ(error_type(*refused), "strict_dynamic_mapping_exception");
  EXPECT_EQ(call(a.api, Verb::put, "/s/_doc/1", R"({"a": "x"})")->status, Status::created);
}

TEST(ServerApi, UpdatesAPartialDocument) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/m/_doc/1", R"({"a": 1, "o": {"x": 1, "y": 2}})");
  const auto updated = call(a.api, Verb::post, "/m/_update/1", R"({"doc": {"o": {"y": 3}, "b": "new"}})");
  EXPECT_EQ(updated->status, Status::ok);
  EXPECT_EQ(*updated->body, parsed(R"({"_index": "m", "_id": "1", "_version": 2, "result": "updated",
    "_shards": {"total": 1, "successful": 1, "failed": 0}, "_seq_no": 2, "_primary_term": 1})"));
  EXPECT_EQ(*call(a.api, Verb::get, "/m/_source/1")->body, parsed(R"({"a": 1, "o": {"x": 1, "y": 3}, "b": "new"})"));

  const auto noop = call(a.api, Verb::post, "/m/_update/1", R"({"doc": {"b": "new"}})");
  EXPECT_EQ(text(*noop->body, "result"), "noop");
  EXPECT_EQ(number(*noop->body, "_version"), 2);
  EXPECT_EQ(number(*call(a.api, Verb::post, "/m/_update/1", R"({"doc": {"b": "new"}, "detect_noop": false})")->body, "_version"), 3);

  const auto missing = call(a.api, Verb::post, "/m/_update/2", R"({"doc": {"a": 1}})");
  EXPECT_EQ(missing->status, Status::not_found);
  EXPECT_EQ(error_type(*missing), "document_missing_exception");
  const auto upserted = call(a.api, Verb::post, "/m/_update/2", R"({"doc": {"a": 1}, "doc_as_upsert": true})");
  EXPECT_EQ(upserted->status, Status::created);
  EXPECT_EQ(*call(a.api, Verb::get, "/m/_source/2")->body, parsed(R"({"a": 1})"));
  call(a.api, Verb::post, "/m/_update/3", R"({"doc": {"a": 1}, "upsert": {"u": 1}})");
  EXPECT_EQ(*call(a.api, Verb::get, "/m/_source/3")->body, parsed(R"({"u": 1})"));
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/m/_update/1", R"({"script": {"source": "x"}})")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/m/_update/1?if_seq_no=1&if_primary_term=1", R"({"doc": {"c": 1}})")), "version_conflict_engine_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/none/_update/1", R"({"doc": {"a": 1}})")), "index_not_found_exception");
}

TEST(ServerApi, ABulkDoesEachActionAndSaysWhichFailed) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.node_name = "n", .cluster_name = "c", .cluster_uuid = "u", .shards = 1, .bulk_items = 6, .refresh_wait_ms = 100});
  const auto bulk = call(a.api, Verb::post, "/b/_bulk",
                         R"({"index": {"_index": "b", "_id": "1"}}
{"f": "one"}
{"create": {"_id": "1"}}
{"f": "dup"}
{"create": {"_id": "2"}}
{"f": "two"}
{"update": {"_id": "2"}}
{"doc": {"g": "x"}}
{"delete": {"_id": "3"}}
{"index": {}}
{"f": "gen"}
)");
  ASSERT_TRUE(bulk && bulk->body);
  EXPECT_EQ(bulk->status, Status::ok);
  EXPECT_TRUE(bulk->body->at("errors").as_bool());
  const auto& items = bulk->body->at("items").as_array();
  ASSERT_EQ(items.size(), 6u);
  const auto item = [&](std::size_t i, std::string_view action) { return items[i].at(action); };
  EXPECT_EQ(number(item(0, "index"), "status"), 201);
  EXPECT_EQ(text(item(0, "index"), "result"), "created");
  EXPECT_EQ(number(item(1, "create"), "status"), 409);
  EXPECT_EQ(text(item(1, "create").at("error"), "type"), "version_conflict_engine_exception");
  EXPECT_EQ(number(item(2, "create"), "status"), 201);
  EXPECT_EQ(number(item(3, "update"), "status"), 200);
  EXPECT_EQ(text(item(3, "update"), "result"), "updated");
  EXPECT_EQ(number(item(4, "delete"), "status"), 404);
  EXPECT_EQ(text(item(4, "delete"), "result"), "not_found");
  EXPECT_EQ(text(item(5, "index"), "_id"), "id-1");
  EXPECT_EQ(text(item(5, "index"), "_index"), "b");
  EXPECT_EQ(*call(a.api, Verb::get, "/b/_source/2")->body, parsed(R"({"f": "two", "g": "x"})"));

  const auto clean = call(a.api, Verb::post, "/_bulk", "{\"delete\": {\"_index\": \"b\", \"_id\": \"1\"}}\n");
  EXPECT_FALSE(clean->body->at("errors").as_bool());
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/_bulk", "{\"upsert\": {\"_index\": \"b\"}}\n{}\n")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/_bulk", "{\"index\": {\"_index\": \"b\"}}\n")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/_bulk", "not json\n")), "x_content_parse_exception");
  const auto no_index = call(a.api, Verb::post, "/_bulk", "{\"index\": {}}\n{}\n");
  EXPECT_EQ(number(no_index->body->at("items").at(0).at("index"), "status"), 400);
  std::string many;
  for (int i = 0; i < 7; ++i) many += "{\"delete\": {\"_index\": \"b\", \"_id\": \"x\"}}\n";
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/_bulk", many)), "illegal_argument_exception");
}

TEST(ServerApi, ABulkWritesManyDocumentsToACommit) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .bulk_turn = 500});
  for (const auto* index : {"/b", "/c"}) ASSERT_TRUE(call(a.api, Verb::put, index, R"({"mappings": {"properties": {"n": {"type": "long"}}}})"));
  call(a.api, Verb::put, "/b/_doc/0", R"({"n": 0})");
  call(a.api, Verb::put, "/c/_doc/0", R"({"n": 0})");
  const auto send = [&](const std::string& body) {
    const auto before = documents.commits();
    const auto reply = call(a.api, Verb::post, "/b/_bulk", body);
    EXPECT_FALSE(reply->body->at("errors").as_bool());
    return std::pair(reply->body->at("items").as_array(), documents.commits() - before);
  };
  std::string many;
  for (int i = 1; i <= 1200; ++i)
    many += "{\"index\": {\"_index\": \"" + std::string(i % 2 == 0 ? "b" : "c") + "\", \"_id\": \"" + std::to_string(i) + "\"}}\n{\"n\": " + std::to_string(i) +
            "}\n";
  const auto [items, commits] = send(many);
  EXPECT_EQ(commits, 6u);  // a commit to each index a turn, 500 actions to a turn
  ASSERT_EQ(items.size(), 1200u);
  EXPECT_EQ(text(items[1199].at("index"), "_id"), "1200");
  EXPECT_EQ(number(items[1199].at("index"), "_seq_no"), 601);
  EXPECT_EQ(*call(a.api, Verb::get, "/c/_source/1199")->body, parsed(R"({"n": 1199})"));

  // An update is made from what the actions before it wrote, to other documents in the same commit.
  const auto [updates, twice] = send(R"({"update": {"_id": "2"}}
{"doc": {"n": 20}}
{"update": {"_id": "4"}}
{"doc": {"n": 40}}
{"update": {"_id": "6"}}
{"doc": {"n": 6}}
{"update": {"_id": "2"}}
{"doc": {"n": 21}}
{"delete": {"_id": "4"}}
{"update": {"_id": "new"}}
{"doc": {"n": 1}, "doc_as_upsert": true}
)");
  EXPECT_EQ(twice, 2u);
  EXPECT_EQ(text(updates[2].at("update"), "result"), "noop");
  EXPECT_EQ(number(updates[3].at("update"), "_version"), 3);
  EXPECT_EQ(text(updates[4].at("delete"), "result"), "deleted");
  EXPECT_EQ(text(updates[5].at("update"), "result"), "created");
  EXPECT_EQ(*call(a.api, Verb::get, "/b/_source/2")->body, parsed(R"({"n": 21})"));
  EXPECT_EQ(call(a.api, Verb::get, "/b/_doc/4")->status, Status::not_found);
}

TEST(ServerApi, ALongBulkLetsOtherRequestsInBetweenItsTurns) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .bulk_turn = 2});
  for (const auto* index : {"/b", "/c"}) ASSERT_TRUE(call(a.api, Verb::put, index, R"({"mappings": {"properties": {"n": {"type": "long"}}}})"));
  a.holding = true;
  std::optional<ApiReply> reply;
  {
    const auto asked = request(Verb::post, "/b/_bulk", R"({"index": {"_id": "1"}}
{"n": 1}
{"index": {"_index": "c", "_id": "1"}}
{"n": 1}
{"create": {"_id": "2"}}
{"n": 2}
{"update": {"_id": "1"}}
{"doc": {"n": 10}}
{"index": {"_index": "c", "_id": "2"}}
{"added": 1}
)");
    a.api.handle(asked, [&](ApiReply given) { reply = std::move(given); });
  }
  EXPECT_FALSE(reply);
  ASSERT_EQ(a.held.size(), 1u);
  EXPECT_EQ(call(a.api, Verb::get, "/b/_doc/1")->status, Status::ok);
  EXPECT_EQ(call(a.api, Verb::get, "/c/_doc/1")->status, Status::ok);
  EXPECT_EQ(call(a.api, Verb::get, "/b/_doc/2")->status, Status::not_found);

  // Written and dropped by others meanwhile, the rest of it finds things as they now stand.
  call(a.api, Verb::put, "/b/_doc/1", R"({"n": 5, "m": 6})");
  call(a.api, Verb::put, "/b/_doc/2", R"({"n": 7})");
  ASSERT_EQ(call(a.api, Verb::delete_, "/c")->status, Status::ok);
  std::size_t turns = 1;
  for (; !a.held.empty(); ++turns) {
    EXPECT_FALSE(reply);
    const auto job = std::move(a.held.front());
    a.held.pop_front();
    job();
  }
  EXPECT_EQ(turns, 3u);
  ASSERT_TRUE(reply);
  const auto& items = reply->body->at("items").as_array();
  ASSERT_EQ(items.size(), 5u);
  EXPECT_EQ(text(items[0].at("index"), "result"), "created");
  EXPECT_EQ(number(items[2].at("create"), "status"), 409);
  EXPECT_EQ(number(items[3].at("update"), "_version"), 3);
  EXPECT_EQ(*call(a.api, Verb::get, "/b/_source/1")->body, parsed(R"({"n": 10, "m": 6})"));
  EXPECT_EQ(text(items[4].at("index"), "result"), "created");
  EXPECT_EQ(call(a.api, Verb::get, "/c/_doc/1")->status, Status::not_found);
}

namespace {

// One index of three documents, refreshed: path a keyword, as the code-search host maps it.
void three_paths(Node& a) {
  ASSERT_TRUE(call(a.api, Verb::put, "/p", R"({"mappings": {"properties": {"path": {"type": "keyword"}, "body": {"type": "text"}}}})"));
  EXPECT_FALSE(call(a.api, Verb::post, "/p/_bulk?refresh=wait_for",
                    "{\"index\": {\"_id\": \"1\"}}\n{\"path\": \"src/a.cpp\", \"body\": \"fox\"}\n"
                    "{\"index\": {\"_id\": \"2\"}}\n{\"path\": \"src/b.cpp\", \"body\": \"fox\"}\n"
                    "{\"index\": {\"_id\": \"3\"}}\n{\"path\": \"README.md\", \"body\": \"dog\"}\n"));
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);
}

}  // namespace

// A search's took holds its fetch, as Elasticsearch's holds its fetch phase: the clock stepped while the store reads the
// page's sources is in it.
TEST(ServerApi, ASearchsTookHoldsItsFetch) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .shards = 1, .refresh_wait_ms = 5000});
  three_paths(a);
  documents.on_get([&] { a.time.at += std::chrono::milliseconds(30); });
  const auto found = call(a.api, Verb::post, "/p/_search", R"({"query": {"match": {"body": "fox"}}})");
  ASSERT_TRUE(found && found->body);
  ASSERT_EQ(found->status, Status::ok);
  EXPECT_EQ(found->body->at("hits").at("hits").as_array().size(), 2u);
  EXPECT_EQ(number(*found->body, "took"), 30);
}

// docvalue_fields with _source false answer from the index alone: no read of the store, and each hit's path under
// "fields", as Elasticsearch gives them.
TEST(ServerApi, DocValueFieldsAskNothingOfTheStore) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .shards = 1, .refresh_wait_ms = 5000});
  three_paths(a);
  // Each search's trips to the document store, the plain one first: fields must add none to them.
  const auto trips_of = [&](std::string_view body) {
    const auto before = documents.trips();
    EXPECT_EQ(call(a.api, Verb::post, "/p/_search", std::string(body))->status, Status::ok);
    const auto after = documents.trips();
    return FakeCluster::Trips{.gets = after.gets - before.gets, .lists = after.lists - before.lists};
  };
  const auto plain = trips_of(R"({"query": {"match": {"body": "fox"}}, "sort": [{"path": "asc"}], "_source": false})");
  EXPECT_EQ(plain.gets, 0u);
  EXPECT_EQ(trips_of(R"({"query": {"match": {"body": "fox"}}, "sort": [{"path": "asc"}], "_source": false, "docvalue_fields": ["path"]})"), plain);
  const auto found = call(a.api, Verb::post, "/p/_search",
                          R"({"query": {"match": {"body": "fox"}}, "sort": [{"path": "asc"}], "_source": false, "docvalue_fields": ["path"]})");
  ASSERT_TRUE(found && found->body);
  ASSERT_EQ(found->status, Status::ok);
  EXPECT_EQ(found->body->at("hits").at("hits"), parsed(R"([
    {"_index": "p", "_id": "1", "_score": null, "fields": {"path": ["src/a.cpp"]}, "sort": ["src/a.cpp", "1"]},
    {"_index": "p", "_id": "2", "_score": null, "fields": {"path": ["src/b.cpp"]}, "sort": ["src/b.cpp", "2"]}])"));
}

// A long past 2^53 is exact, as Elasticsearch's: its doc value, its sort value, and a term query on it, beside its
// neighbour (LDC on 15a784f).
TEST(ServerApi, ALongPast2To53IsExact) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .shards = 1, .refresh_wait_ms = 5000});
  ASSERT_TRUE(call(a.api, Verb::put, "/l", R"({"mappings": {"properties": {"n": {"type": "long"}}}})"));
  EXPECT_FALSE(call(a.api, Verb::post, "/l/_bulk?refresh=wait_for",
                    "{\"index\": {\"_id\": \"1\"}}\n{\"n\": 9007199254740993}\n"
                    "{\"index\": {\"_id\": \"2\"}}\n{\"n\": 9007199254740992}\n"));
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);
  const auto sorted = call(a.api, Verb::post, "/l/_search", R"({"sort": [{"n": "desc"}], "_source": false, "docvalue_fields": ["n"]})");
  ASSERT_TRUE(sorted && sorted->body);
  ASSERT_EQ(sorted->status, Status::ok);
  EXPECT_EQ(sorted->body->at("hits").at("hits"), parsed(R"([
    {"_index": "l", "_id": "1", "_score": null, "fields": {"n": [9007199254740993]}, "sort": [9007199254740993, "1"]},
    {"_index": "l", "_id": "2", "_score": null, "fields": {"n": [9007199254740992]}, "sort": [9007199254740992, "2"]}])"));
  const auto term = call(a.api, Verb::post, "/l/_search", R"({"query": {"term": {"n": 9007199254740993}}, "_source": false})");
  ASSERT_TRUE(term && term->body);
  ASSERT_EQ(term->status, Status::ok);
  EXPECT_EQ(term->body->at("hits").at("hits"), parsed(R"([{"_index": "l", "_id": "1", "_score": 1.0}])"));
}

// Whole numbers at the ends of their types are exact (format 3, section 1), on one shard and on three: each doc value
// and sort value, a search_after from a hit's sort, a term and a terms on each, a range either side of each end, and a
// terms aggregation's keys.
TEST(ServerApi, WholeNumbersAtTheEndsOfTheirTypesAreExact) {
  for (const std::size_t shards : {std::size_t{1}, std::size_t{3}}) {
    SCOPED_TRACE(shards);
    FakeCluster documents, space;
    Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .shards = shards, .refresh_wait_ms = 5000});
    ASSERT_TRUE(call(a.api, Verb::put, "/w", R"({"mappings": {"properties": {"n": {"type": "long"}, "u": {"type": "unsigned_long"}}}})"));
    EXPECT_FALSE(call(a.api, Verb::post, "/w/_bulk?refresh=wait_for",
                      "{\"index\": {\"_id\": \"1\"}}\n{\"n\": -9223372036854775808, \"u\": 0}\n"
                      "{\"index\": {\"_id\": \"2\"}}\n{\"n\": 9007199254740992, \"u\": 9007199254740992}\n"
                      "{\"index\": {\"_id\": \"3\"}}\n{\"n\": 9007199254740993, \"u\": 9007199254740993}\n"
                      "{\"index\": {\"_id\": \"4\"}}\n{\"n\": 9223372036854775807, \"u\": 18446744073709551615}\n"));
    a.indexes.tick(0);
    a.indexes.tick(2000);
    a.api.tick(2000);
    ASSERT_EQ(a.api.waiting(), 0u);
    const auto ids = [&](const std::string& body) {
      const auto found = call(a.api, Verb::post, "/w/_search", body);
      std::vector<std::string> out;
      if (!found || !found->body || found->status != Status::ok) return std::vector<std::string>{"refused: " + body};
      for (const auto& hit : found->body->at("hits").at("hits").as_array()) out.emplace_back(hit.at("_id").as_string());
      return out;
    };
    for (const char* field : {"n", "u"}) {
      SCOPED_TRACE(field);
      const std::string f(field);
      const auto sorted =
          call(a.api, Verb::post, "/w/_search", R"({"sort": [{")" + f + R"(": "asc"}], "_source": false, "docvalue_fields": [")" + f + R"("]})");
      ASSERT_TRUE(sorted && sorted->body);
      ASSERT_EQ(sorted->status, Status::ok);
      const auto& hits = sorted->body->at("hits").at("hits").as_array();
      ASSERT_EQ(hits.size(), 4u);
      const std::vector<std::string> values =
          f == "n" ? std::vector<std::string>{"-9223372036854775808", "9007199254740992", "9007199254740993", "9223372036854775807"}
                   : std::vector<std::string>{"0", "9007199254740992", "9007199254740993", "18446744073709551615"};
      for (std::size_t at = 0; at < 4; ++at) {
        EXPECT_EQ(hits[at].at("_id").as_string(), std::to_string(at + 1));
        EXPECT_EQ(boost::json::serialize(hits[at].at("fields").at(f).at(0)), values[at]);
        EXPECT_EQ(boost::json::serialize(hits[at].at("sort").at(0)), values[at]);
        EXPECT_EQ(ids(R"({"query": {"term": {")" + f + R"(": )" + values[at] + R"(}}, "_source": false})"), std::vector<std::string>{std::to_string(at + 1)});
      }
      EXPECT_EQ(ids(R"({"sort": [{")" + f + R"(": "asc"}], "_source": false, "search_after": [9007199254740992, "2"]})"), (std::vector<std::string>{"3", "4"}));
      EXPECT_EQ(ids(R"({"query": {"range": {")" + f + R"(": {"gt": 9007199254740992, "lte": )" + values[3] + R"(}}}, "_source": false, "sort": [{")" + f +
                    R"(": "asc"}]})"),
                (std::vector<std::string>{"3", "4"}));
      EXPECT_EQ(ids(R"({"query": {"range": {")" + f + R"(": {"gt": )" + values[3] + R"(}}}, "_source": false})"), std::vector<std::string>{});
      EXPECT_EQ(ids(R"({"query": {"range": {")" + f + R"(": {"lt": )" + values[0] + R"(}}}, "_source": false})"), std::vector<std::string>{});
      EXPECT_EQ(ids(R"({"query": {"range": {")" + f + R"(": {"lte": 9007199254740992}}}, "_source": false, "sort": [{")" + f + R"(": "asc"}]})"),
                (std::vector<std::string>{"1", "2"}));
      EXPECT_EQ(
          ids(R"({"query": {"terms": {")" + f + R"(": [)" + values[2] + ", " + values[3] + R"(]}}, "_source": false, "sort": [{")" + f + R"(": "asc"}]})"),
          (std::vector<std::string>{"3", "4"}));
      // A terms aggregation's keys, each exact, merged across the shards: one document each, in the keys' order.
      const auto terms = call(a.api, Verb::post, "/w/_search", R"({"size": 0, "aggs": {"t": {"terms": {"field": ")" + f + R"("}}}})");
      ASSERT_TRUE(terms && terms->body);
      ASSERT_EQ(terms->status, Status::ok);
      const auto& buckets = terms->body->at("aggregations").at("t").at("buckets").as_array();
      ASSERT_EQ(buckets.size(), 4u);
      for (std::size_t at = 0; at < 4; ++at) {
        EXPECT_EQ(boost::json::serialize(buckets[at].at("key")), values[at]);
        EXPECT_EQ(buckets[at].at("doc_count"), 1);
      }
    }
  }
}

// B11: a document accepted once is never refused later. A stored source holding 300 in a byte and 1e39 in a float, as
// the store holds what a client sent before the API's range checks, is indexed when the shard is rebuilt whole from it:
// the shard holds the document, with no refusal, and answers for it.
TEST(ServerApi, AShardRebuiltWholeIndexesItsSourceAsItWasAccepted) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .shards = 1});
  Node b(documents, space, "b", ApiOptions{.cluster_uuid = "", .shards = 1});
  ASSERT_TRUE(call(a.api, Verb::put, "/r", R"({"mappings": {"properties": {"b": {"type": "byte"}, "f": {"type": "float"}, "t": {"type": "keyword"}}}})"));
  a.store.put("r", "1", R"({"b": 300, "f": 1e39, "t": "kept"})");  // behind the API, which would refuse it
  a.indexes.tick(0);
  a.indexes.tick(2000);

  documents.take_over("r", "b");  // a shard's writer is its index's owner
  space.hide_objects();
  const auto bound = fintan::index::IndexesBounds{}.missing_ms;
  b.indexes.changed("r");
  b.indexes.tick(3000);
  const auto report = b.indexes.tick(3000 + bound);
  EXPECT_TRUE(report.unreadable.empty());
  ASSERT_EQ(report.rebuilt.size(), 1u);
  b.indexes.tick(4000 + bound);
  b.indexes.tick(6000 + bound);

  const auto found = call(b.api, Verb::post, "/r/_search", R"({"query": {"term": {"t": "kept"}}})");
  ASSERT_TRUE(found && found->body);
  ASSERT_EQ(found->status, Status::ok);
  const auto& hits = found->body->at("hits").at("hits").as_array();
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].at("_id"), "1");
  EXPECT_EQ(hits[0].at("_source"), parsed(R"({"b": 300, "f": 1e39, "t": "kept"})"));  // the source as it was sent
  const auto by_float = call(b.api, Verb::post, "/r/_search", R"({"query": {"range": {"f": {"gte": 1e38}}}, "_source": false})");
  ASSERT_TRUE(by_float && by_float->body);
  EXPECT_EQ(by_float->body->at("hits").at("total").at("value"), 1);
}

// A bulk's took is the steady time from its start to its answer, in whole milliseconds, rounded down.
TEST(ServerApi, ABulksTookIsItsTime) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.cluster_uuid = "", .bulk_turn = 1});
  ASSERT_TRUE(call(a.api, Verb::put, "/b", R"({"mappings": {"properties": {"n": {"type": "long"}}}})"));
  a.holding = true;
  std::optional<ApiReply> reply;
  a.api.handle(request(Verb::post, "/b/_bulk",
                       "{\"index\": {\"_id\": \"1\"}}\n{\"n\": 1}\n{\"index\": {\"_id\": \"2\"}}\n{\"n\": 2}\n"
                       "{\"index\": {\"_id\": \"3\"}}\n{\"n\": 3}\n"),
               [&](ApiReply given) { reply = std::move(given); });
  ASSERT_FALSE(reply);
  std::size_t turns = 1;
  for (; !a.held.empty(); ++turns) {
    a.time.at += std::chrono::microseconds(7999);
    const auto job = std::move(a.held.front());
    a.held.pop_front();
    job();
  }
  EXPECT_EQ(turns, 3u);
  ASSERT_TRUE(reply);
  EXPECT_EQ(number(*reply->body, "took"), 15);  // two turns of 7.999 ms
}

TEST(ServerApi, ARefreshWaitsForEveryShard) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.node_name = "n", .cluster_name = "c", .cluster_uuid = "u", .shards = 2, .bulk_items = 10, .refresh_wait_ms = 5000});
  EXPECT_FALSE(call(a.api, Verb::put, "/r/_doc/1?refresh=wait_for", R"({"t": "one"})"));
  EXPECT_EQ(a.api.waiting(), 1u);
  a.indexes.tick(0);
  a.api.tick(0);
  EXPECT_EQ(a.api.waiting(), 1u);  // pulled, not flushed

  std::optional<ApiReply> answer;
  a.api.handle(request(Verb::post, "/r/_refresh"), [&](ApiReply reply) { answer = std::move(reply); });
  EXPECT_FALSE(answer);
  a.indexes.tick(2000);  // past the flush's age
  a.api.tick(2000);
  EXPECT_EQ(a.api.waiting(), 0u);
  ASSERT_TRUE(answer);
  EXPECT_EQ(*answer->body, parsed(R"({"_shards": {"total": 2, "successful": 2, "failed": 0}})"));
  EXPECT_EQ(a.indexes.status("r")->documents, 1u);  // decoded under the index's mapping
  EXPECT_TRUE(a.indexes.schema("r")->find("t.keyword"));

  // Nothing written since: answered at once.
  EXPECT_TRUE(call(a.api, Verb::get, "/r/_refresh"));
  EXPECT_TRUE(call(a.api, Verb::post, "/_refresh"));
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/none/_refresh")), "index_not_found_exception");

  // refresh=true says it forced one; a refresh never committed is answered once its wait has passed.
  EXPECT_FALSE(call(a.api, Verb::put, "/r/_doc/2?refresh=true", R"({"t": "two"})"));
  a.api.tick(3000);
  a.api.tick(7999);
  EXPECT_EQ(a.api.waiting(), 1u);
  a.api.tick(8000);
  EXPECT_EQ(a.api.waiting(), 0u);
  EXPECT_EQ(call(a.api, Verb::put, "/r/_doc/3?refresh=false", "{}")->status, Status::created);
  EXPECT_EQ(error_type(*call(a.api, Verb::put, "/r/_doc/3?refresh=soon", "{}")), "illegal_argument_exception");
}

TEST(ServerApi, AnotherNodeReadsAndDoesNotWrite) {
  FakeCluster documents, space;
  Node a(documents, space, "a"), b(documents, space, "b");
  call(a.api, Verb::put, "/x/_doc/1", R"({"v": 1})");
  EXPECT_EQ(*call(b.api, Verb::get, "/x/_source/1")->body, parsed(R"({"v": 1})"));
  const auto refused = call(b.api, Verb::put, "/x/_doc/2", R"({"v": 2})");
  EXPECT_EQ(refused->status, Status::service_unavailable);
  EXPECT_EQ(error_type(*refused), "unavailable_shards_exception");
  EXPECT_EQ(call(b.api, Verb::delete_, "/x")->status, Status::service_unavailable);
}

TEST(ServerApi, SearchesCountsAndMultiSearchesAnIndex) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.node_name = "n", .cluster_name = "c", .cluster_uuid = "u", .shards = 1, .bulk_items = 10, .refresh_wait_ms = 5000});
  ASSERT_TRUE(call(a.api, Verb::put, "/m", R"({"mappings": {"properties": {"title": {"type": "text"}, "n": {"type": "long"}, "tag": {"type": "keyword"}}}})"));
  EXPECT_FALSE(call(a.api, Verb::post, "/m/_bulk?refresh=wait_for",
                    "{\"index\": {\"_id\": \"1\"}}\n{\"title\": \"the quick fox\", \"n\": 1, \"tag\": \"x\"}\n"
                    "{\"index\": {\"_id\": \"2\"}}\n{\"title\": \"a lazy dog\", \"n\": 2, \"tag\": \"y\"}\n"
                    "{\"index\": {\"_id\": \"3\"}}\n{\"title\": \"the fox again\", \"n\": 3, \"tag\": \"x\"}\n"));
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);

  const auto found =
      call(a.api, Verb::post, "/m/_search", R"({"query": {"match": {"title": "fox"}}, "sort": [{"n": "desc"}], "aggs": {"t": {"terms": {"field": "tag"}}}})");
  ASSERT_TRUE(found && found->body);
  EXPECT_EQ(found->status, Status::ok);
  EXPECT_EQ(found->body->at("hits").at("total"), parsed(R"({"value": 2, "relation": "eq"})"));
  const auto& hits = found->body->at("hits").at("hits").as_array();
  ASSERT_EQ(hits.size(), 2u);
  EXPECT_EQ(text(hits[0], "_id"), "3");
  EXPECT_EQ(hits[0].at("_source"), parsed(R"({"title": "the fox again", "n": 3, "tag": "x"})"));
  EXPECT_EQ(hits[0].at("sort"), parsed(R"([3, "3"])"));
  EXPECT_EQ(found->body->at("aggregations").at("t").at("buckets"), parsed(R"([{"key": "x", "doc_count": 2}])"));

  // The next page, after the first hit; URL parameters as well as the body.
  const auto after =
      call(a.api, Verb::get, "/m/_search?size=1&_source=false", R"({"query": {"match": {"title": "fox"}}, "sort": [{"n": "desc"}], "search_after": [3, "3"]})");
  ASSERT_TRUE(after && after->body);
  ASSERT_EQ(after->body->at("hits").at("hits").as_array().size(), 1u);
  EXPECT_EQ(text(after->body->at("hits").at("hits").as_array()[0], "_id"), "1");
  EXPECT_FALSE(after->body->at("hits").at("hits").as_array()[0].as_object().contains("_source"));

  const auto counted = call(a.api, Verb::get, "/m/_count", R"({"query": {"term": {"tag": "x"}}})");
  ASSERT_TRUE(counted && counted->body);
  EXPECT_EQ(*counted->body, parsed(R"({"count": 2, "_shards": {"total": 1, "successful": 1, "skipped": 0, "failed": 0}})"));
  EXPECT_EQ(number(*call(a.api, Verb::post, "/m/_count")->body, "count"), 3);

  const auto many =
      call(a.api, Verb::post, "/_msearch",
           "{\"index\": \"m\"}\n{\"query\": {\"term\": {\"n\": 2}}}\n{\"index\": \"absent\"}\n{}\n{\"index\": \"m\"}\n{\"query\": {\"nonsense\": {}}}\n");
  ASSERT_TRUE(many && many->body);
  const auto& responses = many->body->at("responses").as_array();
  ASSERT_EQ(responses.size(), 3u);
  EXPECT_EQ(number(responses[0], "status"), 200);
  EXPECT_EQ(text(responses[0].at("hits").at("hits").as_array()[0], "_id"), "2");
  EXPECT_EQ(number(responses[1], "status"), 404);
  EXPECT_EQ(text(responses[1].at("error"), "type"), "index_not_found_exception");
  EXPECT_EQ(number(responses[2], "status"), 400);
  EXPECT_EQ(text(responses[2].at("error"), "type"), "parsing_exception");

  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/absent/_search")), "index_not_found_exception");
  // A hit's highlight, from its stored source; an engine not built is refused, hits or none.
  const auto lit =
      call(a.api, Verb::post, "/m/_search", R"({"query": {"match": {"title": "lazy"}}, "_source": false, "highlight": {"fields": {"title": {}}}})");
  ASSERT_TRUE(lit && lit->body);
  EXPECT_EQ(lit->body->at("hits").at("hits").as_array().at(0).at("highlight"), parsed(R"({"title": ["a <em>lazy</em> dog"]})"));
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/m/_search",
                             R"({"query": {"match": {"title": "nowhere"}}, "highlight": {"type": "unified", "fields": {"title": {}}}})")),
            "illegal_argument_exception");
  // The URL's q is a query_string query, and replaces the body's query.
  const auto q = call(a.api, Verb::get, "/m/_search?q=fox", R"({"query": {"term": {"tag": "y"}}})");
  ASSERT_TRUE(q && q->body);
  EXPECT_EQ(number(q->body->at("hits").at("total"), "value"), 2);
  EXPECT_EQ(number(*call(a.api, Verb::get, "/m/_count?q=x&df=tag")->body, "count"), 2);
  EXPECT_EQ(number(*call(a.api, Verb::get, "/m/_count?q=lazy", R"({"query": {"term": {"tag": "x"}}})")->body, "count"), 1);
  EXPECT_EQ(number(*call(a.api, Verb::get, "/m/_count?q=fox,again&df=title")->body, "count"), 2);
  EXPECT_EQ(number(*call(a.api, Verb::get, "/m/_count?q=fox,again&df=title&default_operator=AND")->body, "count"), 1);
  EXPECT_EQ(error_type(*call(a.api, Verb::get, "/m/_search?q=fox&analyzer=standard")), "illegal_argument_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::get, "/m/_search?q=title:(fox")), "query_shard_exception");
  EXPECT_EQ(error_type(*call(a.api, Verb::post, "/m/_search", R"({"query": {"term": {"title": {"value": "a", "boost": 3}}}})")), "illegal_argument_exception");
}

// A keyword is kept whole up to Elasticsearch's 32,766 bytes, and a value past that refuses its document as an immense
// term rather than being dropped unseen; ignore_above counts code points, so the dynamic .keyword holds 256 two-byte
// characters. A text word past 255 UTF-16 units is cut into pieces and found by them.
TEST(ServerApi, AKeywordIsKeptWholeToTheTermBound) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.node_name = "n", .cluster_name = "c", .cluster_uuid = "u", .shards = 1, .bulk_items = 10, .refresh_wait_ms = 5000});
  ASSERT_TRUE(call(a.api, Verb::put, "/m", R"({"mappings": {"properties": {"tag": {"type": "keyword"}}}})"));
  std::string kept, ignored;
  for (int i = 0; i < 256; ++i) kept += "\xC3\xA9";  // e acute, 512 bytes
  ignored = kept + "\xC3\xA9";
  const std::string word(300, 'w');
  const std::string longest(32766, 'k');
  const std::string body = "{\"index\": {\"_id\": \"1\"}}\n{\"title\": \"" + kept + "\"}\n" + "{\"index\": {\"_id\": \"2\"}}\n{\"title\": \"" + ignored +
                           "\"}\n" + "{\"index\": {\"_id\": \"3\"}}\n{\"title\": \"b\", \"tag\": \"" + longest + "\"}\n" +
                           "{\"index\": {\"_id\": \"4\"}}\n{\"body\": \"x " + word + " y\"}\n";
  EXPECT_FALSE(call(a.api, Verb::post, "/m/_bulk?refresh=wait_for", body));
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);

  const auto ids = [&](std::string_view query) {
    std::vector<std::string> out;
    const auto found = call(a.api, Verb::post, "/m/_search", std::string(query));
    EXPECT_TRUE(found && found->body && found->status == Status::ok) << query;
    if (!found || !found->body || !found->body->as_object().contains("hits")) return out;
    for (const auto& hit : found->body->at("hits").at("hits").as_array()) out.push_back(text(hit, "_id"));
    return out;
  };
  EXPECT_EQ(ids(R"({"query": {"term": {"title.keyword": ")" + kept + R"("}}})"), (std::vector<std::string>{"1"}));
  EXPECT_TRUE(ids(R"({"query": {"term": {"title.keyword": ")" + ignored + R"("}}})").empty());  // past ignore_above
  EXPECT_EQ(ids(R"({"query": {"exists": {"field": "title.keyword"}}, "sort": [{"title.keyword": "asc"}]})"), (std::vector<std::string>{"3", "1"}));
  EXPECT_EQ(ids(R"({"query": {"term": {"tag": ")" + longest + R"("}}})"), (std::vector<std::string>{"3"}));
  EXPECT_EQ(ids(R"({"query": {"exists": {"field": "title"}}, "sort": [{"title.keyword": "asc"}]})"), (std::vector<std::string>{"3", "1", "2"}));
  EXPECT_EQ(ids(R"({"query": {"match": {"body": ")" + word + R"("}}})"), (std::vector<std::string>{"4"}));
  EXPECT_EQ(ids(R"({"query": {"match": {"body": ")" + std::string(45, 'w') + R"("}}})"), (std::vector<std::string>{"4"}));  // the second piece

  const auto grouped = call(a.api, Verb::post, "/m/_search", R"({"size": 0, "aggs": {"t": {"terms": {"field": "title.keyword"}}}})");
  ASSERT_TRUE(grouped && grouped->body);
  EXPECT_EQ(grouped->body->at("aggregations").at("t").at("buckets"), parsed(R"([{"key": "b", "doc_count": 1}, {"key": ")" + kept + R"(", "doc_count": 1}])"));

  const auto immense = call(a.api, Verb::put, "/m/_doc/5", R"({"tag": ")" + longest + R"(k"})");
  ASSERT_TRUE(immense && immense->body);
  EXPECT_EQ(immense->status, Status::bad_request);
  EXPECT_EQ(error_type(*immense), "document_parsing_exception");
  EXPECT_NE(text(immense->body->at("error"), "reason").find("immense term"), std::string::npos) << text(immense->body->at("error"), "reason");
  EXPECT_EQ(call(a.api, Verb::get, "/m/_doc/5")->status, Status::not_found);
}

// Elasticsearch's wildcard field: a value of any length, matched whole by term, prefix, wildcard and regexp, each with
// case_insensitive as keyword fields take it too; it is not sorted on nor aggregated.
TEST(ServerApi, AWildcardFieldMatchesItsWholeValues) {
  FakeCluster documents, space;
  Node a(documents, space, "a", ApiOptions{.node_name = "n", .cluster_name = "c", .cluster_uuid = "u", .shards = 2, .bulk_items = 10, .refresh_wait_ms = 5000});
  ASSERT_TRUE(call(a.api, Verb::put, "/m", R"({"mappings": {"properties": {"path": {"type": "wildcard"}, "tag": {"type": "keyword"},
                                                                       "short": {"type": "wildcard", "ignore_above": 3}}}})"));
  const auto mapped = call(a.api, Verb::get, "/m/_mapping");
  ASSERT_TRUE(mapped && mapped->body);
  EXPECT_EQ(mapped->body->at("m").at("mappings").at("properties").at("path"), parsed(R"({"type": "wildcard"})"));
  EXPECT_EQ(mapped->body->at("m").at("mappings").at("properties").at("short"), parsed(R"({"type": "wildcard", "ignore_above": 3})"));

  const std::string longest(40000, 'q');  // past a keyword's term bound, which a wildcard field does not have
  const std::string body =
      "{\"index\": {\"_id\": \"1\"}}\n{\"path\": \"src/Main.c\", \"tag\": \"Red\", \"short\": \"abc\"}\n"
      "{\"index\": {\"_id\": \"2\"}}\n{\"path\": [\"src/util.h\", \"docs/a.md\"], \"short\": \"abcd\"}\n"
      "{\"index\": {\"_id\": \"3\"}}\n{\"path\": \"" +
      longest +
      "\", \"tag\": \"red\"}\n"
      "{\"index\": {\"_id\": \"4\"}}\n{\"tag\": \"blue\"}\n";
  const auto bulk = call(a.api, Verb::post, "/m/_bulk?refresh=wait_for", body);
  a.indexes.tick(0);
  a.indexes.tick(2000);
  a.api.tick(2000);
  ASSERT_EQ(a.api.waiting(), 0u);
  (void)bulk;

  const auto ids = [&](std::string_view query) {
    std::vector<std::string> out;
    const auto found = call(a.api, Verb::post, "/m/_search", R"({"query": )" + std::string(query) + "}");
    EXPECT_TRUE(found && found->body && found->status == Status::ok) << query;
    if (!found || !found->body || !found->body->as_object().contains("hits")) return out;
    for (const auto& hit : found->body->at("hits").at("hits").as_array()) out.push_back(text(hit, "_id"));
    std::sort(out.begin(), out.end());
    return out;
  };
  using Ids = std::vector<std::string>;
  EXPECT_EQ(ids(R"({"term": {"path": "src/Main.c"}})"), (Ids{"1"}));
  EXPECT_TRUE(ids(R"({"term": {"path": "src/main.c"}})").empty());
  EXPECT_EQ(ids(R"({"term": {"path": {"value": "SRC/MAIN.C", "case_insensitive": true}}})"), (Ids{"1"}));
  EXPECT_EQ(ids(R"({"term": {"path": ")" + longest + R"("}})"), (Ids{"3"}));
  EXPECT_EQ(ids(R"({"terms": {"path": ["docs/a.md", "src/Main.c"]}})"), (Ids{"1", "2"}));
  EXPECT_EQ(ids(R"({"prefix": {"path": "src/"}})"), (Ids{"1", "2"}));
  EXPECT_EQ(ids(R"({"wildcard": {"path": "*.c"}})"), (Ids{"1"}));
  EXPECT_EQ(ids(R"({"wildcard": {"path": {"value": "*MAIN*", "case_insensitive": true}}})"), (Ids{"1"}));
  EXPECT_EQ(ids(R"({"wildcard": {"path": "q*q"}})"), (Ids{"3"}));
  EXPECT_EQ(ids(R"({"regexp": {"path": "[a-z]+/[a-z]+\\.[ch]"}})"), (Ids{"2"}));
  // Lucene 9 folds a regexp's single characters, not its ranges: [a-z] stays lower case.
  EXPECT_EQ(ids(R"({"regexp": {"path": {"value": "[a-z]+/[a-z]+\\.[ch]", "case_insensitive": true}}})"), (Ids{"2"}));
  EXPECT_EQ(ids(R"({"regexp": {"path": {"value": "SRC/main\\.C", "case_insensitive": true}}})"), (Ids{"1"}));
  EXPECT_EQ(ids(R"({"exists": {"field": "path"}})"), (Ids{"1", "2", "3"}));
  EXPECT_EQ(ids(R"({"exists": {"field": "short"}})"), (Ids{"1"}));  // past ignore_above
  EXPECT_EQ(ids(R"({"term": {"tag": {"value": "RED", "case_insensitive": true}}})"), (Ids{"1", "3"}));
  EXPECT_EQ(ids(R"({"prefix": {"tag": {"value": "B", "case_insensitive": true}}})"), (Ids{"4"}));
  EXPECT_EQ(ids(R"({"query_string": {"query": "path:src*"}})"), (Ids{"1", "2"}));

  const auto source = call(a.api, Verb::get, "/m/_doc/2");
  ASSERT_TRUE(source && source->body);
  EXPECT_EQ(source->body->at("_source").at("path"), parsed(R"(["src/util.h", "docs/a.md"])"));

  const auto sorted = call(a.api, Verb::post, "/m/_search", R"({"sort": [{"path": "asc"}]})");
  ASSERT_TRUE(sorted);
  EXPECT_EQ(sorted->status, Status::bad_request);
  const auto grouped = call(a.api, Verb::post, "/m/_search", R"({"size": 0, "aggs": {"p": {"terms": {"field": "path"}}}})");
  ASSERT_TRUE(grouped);
  EXPECT_EQ(grouped->status, Status::bad_request);
}

TEST(ServerApi, EveryRouteAsksWhatItsCallerMayDo) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mail/_doc/1", R"({"t": "one"})");
  struct Route {
    Verb method;
    std::string path;  // after the index
    std::string body;
    std::vector<server::Privilege> any_of;
  };
  using enum server::Privilege;
  const std::vector<Route> routes{
      {Verb::get, "", "", {read, write, manage}},
      {Verb::head, "", "", {read, write, manage}},
      {Verb::get, "/_mapping", "", {read, write, manage}},
      {Verb::put, "/_mapping", R"({"properties": {"k": {"type": "keyword"}}})", {manage}},
      {Verb::get, "/_doc/1", "", {read}},
      {Verb::head, "/_doc/1", "", {read}},
      {Verb::get, "/_source/1", "", {read}},
      {Verb::post, "/_search", "", {read}},
      {Verb::get, "/_count", "", {read}},
      {Verb::put, "/_doc/1", R"({"t": "two"})", {write}},
      {Verb::post, "/_doc", R"({"t": "two"})", {write}},
      {Verb::put, "/_create/9", R"({"t": "two"})", {write}},
      {Verb::post, "/_update/1", R"({"doc": {"t": "three"}})", {write}},
      {Verb::delete_, "/_doc/9", "", {write}},
      {Verb::put, "", "", {manage}},
      {Verb::delete_, "", "", {manage}},
  };
  for (const auto& route : routes) {
    for (const auto held : {read, write, manage}) {
      const auto allowed = std::find(route.any_of.begin(), route.any_of.end(), held) != route.any_of.end();
      // The grant is on mail alone; "none" does not exist, and the answer must not tell.
      const server::Access access("bob", {{.indices = {"mail"}, .privileges = {held}}});
      const auto name = std::string(server::privilege_name(held)) + " on " + std::string(boost::beast::http::to_string(route.method)) + " " + route.path;
      if (!allowed) {
        const auto refused = call_as(access, a.api, route.method, "/mail" + route.path, route.body);
        EXPECT_EQ(refused.status, Status::forbidden) << name;
        if (route.method != Verb::head) {
          EXPECT_EQ(error_type(refused), "security_exception") << name;
        }
      }
      EXPECT_EQ(call_as(access, a.api, route.method, "/none" + route.path, route.body).status, Status::forbidden) << name << ", another index";
      if (allowed) {
        EXPECT_NE(call_as(access, a.api, route.method, "/mail" + route.path, route.body).status, Status::forbidden) << name;
        if (!a.indexes.schema("mail")) call(a.api, Verb::put, "/mail/_doc/1", R"({"t": "one"})");
      }
    }
  }
  // A request nobody gave an access to is refused.
  EXPECT_EQ(call_as(server::Access(), a.api, Verb::get, "/mail/_doc/1").status, Status::forbidden);
}

TEST(ServerApi, ABodysIndexesAreEachChecked) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mine/_doc/1", R"({"t": "one"})");
  call(a.api, Verb::put, "/theirs/_doc/1", R"({"t": "one"})");
  const server::Access access("bob", {{.indices = {"mine", "new"}, .privileges = {server::Privilege::read, server::Privilege::write}}});

  const auto bulk = call_as(access, a.api, Verb::post, "/mine/_bulk",
                            "{\"index\": {\"_id\": \"2\"}}\n{\"t\": \"two\"}\n"
                            "{\"index\": {\"_index\": \"theirs\", \"_id\": \"2\"}}\n{\"t\": \"two\"}\n"
                            "{\"delete\": {\"_index\": \"theirs\", \"_id\": \"1\"}}\n"
                            "{\"update\": {\"_index\": \"theirs\", \"_id\": \"1\"}}\n{\"doc\": {\"t\": \"x\"}}\n"
                            "{\"index\": {\"_index\": \"new\", \"_id\": \"1\"}}\n{\"t\": \"two\"}\n");
  ASSERT_TRUE(bulk.body);
  const auto& items = bulk.body->at("items").as_array();
  ASSERT_EQ(items.size(), 5u);
  EXPECT_EQ(number(items[0].at("index"), "status"), 201);
  EXPECT_EQ(number(items[1].at("index"), "status"), 403);
  EXPECT_EQ(number(items[2].at("delete"), "status"), 403);
  EXPECT_EQ(number(items[3].at("update"), "status"), 403);
  EXPECT_EQ(number(items[4].at("index"), "status"), 403);  // writing does not create an index: that is manage
  EXPECT_FALSE(a.indexes.schema("new"));
  EXPECT_EQ(call(a.api, Verb::get, "/theirs/_doc/1")->status, Status::ok);
  EXPECT_EQ(call(a.api, Verb::get, "/theirs/_doc/2")->status, Status::not_found);

  const auto searches = call_as(access, a.api, Verb::post, "/mine/_msearch", "{}\n{}\n{\"index\": \"theirs\"}\n{}\n");
  ASSERT_TRUE(searches.body);
  const auto& responses = searches.body->at("responses").as_array();
  ASSERT_EQ(responses.size(), 2u);
  EXPECT_EQ(number(responses[0], "status"), 200);
  EXPECT_EQ(number(responses[1], "status"), 403);

  const auto gets =
      call_as(access, a.api, Verb::post, "/mine/_mget", R"({"docs": [{"_index": "theirs", "_id": "1"}, {"_index": "none", "_id": "1"}, {"_id": "1"}]})");
  ASSERT_TRUE(gets.body);
  const auto& docs = gets.body->at("docs").as_array();
  ASSERT_EQ(docs.size(), 3u);
  for (const auto at : {0u, 1u}) {  // whether or not there is such an index
    EXPECT_EQ(text(docs[at].at("error"), "type"), "security_exception");
    EXPECT_FALSE(docs[at].as_object().contains("_source"));
  }
  EXPECT_TRUE(docs[2].at("found").as_bool());

  // A list of every index names only those the caller may see.
  const auto mappings = call_as(access, a.api, Verb::get, "/_mapping");
  ASSERT_TRUE(mappings.body);
  EXPECT_TRUE(mappings.body->as_object().contains("mine"));
  EXPECT_FALSE(mappings.body->as_object().contains("theirs"));
}

TEST(ServerApi, ARefreshIsAWritersOrAManagers) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  call(a.api, Verb::put, "/mine", "");
  call(a.api, Verb::put, "/theirs", "");
  const server::Access reader("bob", {{.indices = {"*"}, .privileges = {server::Privilege::read}}});
  const server::Access writer("bob", {{.indices = {"mine"}, .privileges = {server::Privilege::write}}});
  EXPECT_EQ(call_as(reader, a.api, Verb::post, "/mine/_refresh").status, Status::forbidden);
  EXPECT_EQ(call_as(writer, a.api, Verb::post, "/theirs/_refresh").status, Status::forbidden);
  EXPECT_EQ(call_as(writer, a.api, Verb::post, "/mine/_refresh").status, Status::ok);
  // Every index: those the caller may refresh.
  EXPECT_EQ(number(call_as(writer, a.api, Verb::post, "/_refresh").body->at("_shards"), "total"), 1);
  EXPECT_EQ(number(call_as(reader, a.api, Verb::post, "/_refresh").body->at("_shards"), "total"), 0);
}

TEST(ServerApi, AnAdministratorKeepsTheRoles) {
  FakeCluster documents, space;
  Node a(documents, space, "a");
  const std::string readers = R"({"indices": [{"names": ["mail"], "privileges": ["read"]}], "metadata": {"scopes": ["mail.read"]}})";
  const auto empty = call(a.api, Verb::get, "/_security/role");
  EXPECT_EQ(empty->status, Status::ok);
  EXPECT_TRUE(empty->body->as_object().empty());
  EXPECT_EQ(call(a.api, Verb::get, "/_security/role/readers")->status, Status::not_found);

  const auto made = call(a.api, Verb::put, "/_security/role/readers?refresh=true", readers);
  EXPECT_EQ(made->status, Status::ok);
  EXPECT_EQ(*made->body, parsed(R"({"role": {"created": true}})"));
  EXPECT_EQ(*call(a.api, Verb::post, "/_security/role/readers", readers)->body, parsed(R"({"role": {"created": false}})"));
  const auto got = call(a.api, Verb::get, "/_security/role/readers,none");
  EXPECT_EQ(got->status, Status::ok);
  EXPECT_EQ(got->body->as_object().size(), 1u);
  EXPECT_EQ(got->body->at("readers").at("metadata"), parsed(R"({"scopes": ["mail.read"]})"));
  EXPECT_TRUE(call(a.api, Verb::get, "/_security/role")->body->as_object().contains("readers"));
  EXPECT_EQ(call(a.api, Verb::put, "/_security/role/x", R"({"run_as": ["bob"]})")->status, Status::bad_request);

  // What it grants is what its holder may do.
  call(a.api, Verb::put, "/mail/_doc/1", R"({"t": "one"})");
  const auto holder = server::access_of({.subject = "bob", .scopes = {"mail.read"}, .groups = {}}, a.roles.granted(), {});
  EXPECT_EQ(call_as(holder, a.api, Verb::get, "/mail/_doc/1").status, Status::ok);
  EXPECT_EQ(call_as(holder, a.api, Verb::delete_, "/mail/_doc/1").status, Status::forbidden);

  // No grant, however wide, reaches the roles, nor an index the roles' keys.
  const server::Access widest("bob", {{.indices = {"*"}, .privileges = {server::Privilege::read, server::Privilege::write, server::Privilege::manage}}});
  for (const auto& [method, path] : std::vector<std::pair<Verb, std::string>>{{Verb::get, "/_security/role"},
                                                                              {Verb::get, "/_security/role/readers"},
                                                                              {Verb::put, "/_security/role/mine"},
                                                                              {Verb::delete_, "/_security/role/readers"},
                                                                              {Verb::get, "/_security/other"}}) {
    const auto refused = call_as(widest, a.api, method, path, readers);
    EXPECT_EQ(refused.status, Status::forbidden) << path;
    EXPECT_EQ(error_type(refused), "security_exception") << path;
  }

  const auto gone = call(a.api, Verb::delete_, "/_security/role/readers");
  EXPECT_EQ(gone->status, Status::ok);
  EXPECT_EQ(*gone->body, parsed(R"({"found": true})"));
  EXPECT_EQ(call(a.api, Verb::delete_, "/_security/role/readers")->status, Status::not_found);
  const auto former = server::access_of({.subject = "bob", .scopes = {"mail.read"}, .groups = {}}, a.roles.granted(), {});
  EXPECT_EQ(call_as(former, a.api, Verb::get, "/mail/_doc/1").status, Status::forbidden);
}
